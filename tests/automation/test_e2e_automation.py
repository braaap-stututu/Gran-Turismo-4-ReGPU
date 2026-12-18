#!/usr/bin/env python3
"""End-to-end automated integration test suite for GT4 ReGPU (retail gt4pc.exe).

Exercises all autonomous agent capabilities against real compiled gt4pc.exe instances:
  1. Immediate direct-race launch (skipping menus) with custom opponents, grid size, standing start,
     multi-car state readback, and on-demand PNG screenshot verification.
  2. Live car control (throttle, steering, braking, and controlling AI cars).
  3. Moving / teleporting cars around the track (by track distance+lane+lateral AND world coords,
     with initial speed).
  4. Sampling GT4's course spline and following an arbitrary custom offset spline with bounded CTE.
  5. Deterministic pause, exact N-frame stepping, and instant DynamicsConductor snapshot save/restore.
  6. Free camera override + screenshot + hot race switching (launch_race without restarting exe).
  7. Autonomous closed-loop menu navigation using UI widget-tree introspection + live pad input.
  8. Parallel multi-instance spawn (2 isolated headless instances running simultaneously).

Usage:
  python3 tests/automation/test_e2e_automation.py [-v] [TestName...]
"""
import json
import math
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import gt4_auto  # noqa: E402


def assert_non_black_png(png_bytes: bytes) -> None:
    assert png_bytes[:8] == b"\x89PNG\r\n\x1a\n", "not a valid PNG header"
    assert len(png_bytes) > 5000, f"PNG unexpectedly tiny ({len(png_bytes)} bytes)"
    try:
        import io
        import numpy as np
        from PIL import Image

        im = Image.open(io.BytesIO(png_bytes)).convert("L")
        arr = np.asarray(im, dtype=float)
        mean_luma = float(arr.mean())
        assert mean_luma > 5.0, f"screenshot appears blank/black (mean luma {mean_luma:.2f})"
    except ImportError:
        pass


class TestRaceAutomationE2E(unittest.TestCase):
    """Single shared hidden GPU instance for fast comprehensive race feature verification."""

    inst: gt4_auto.GT4Instance
    gt4: gt4_auto.GT4Client

    @classmethod
    def setUpClass(cls) -> None:
        cls.inst = gt4_auto.GT4Instance.launch(
            direct_race={
                "course": "tsukuba",
                "car": "ka_01",
                "opponents": ["today_g_85", "midget2_d_type_98"],
                "grid_cars": 3,
                "camera": 2,
                "start_type": "standing",
                "skip_countdown": True,
            },
            hidden=True,
            speed=4.0,
            physics_hz=60,
            render_scale=1.0,
            clock_seed=42,
        )
        cls.gt4 = cls.inst.client
        st = cls.gt4.wait_for_race(timeout=60.0, min_cars=3)
        # Drop back to real-time 1x once on the grid and wait for countdown to finish.
        cls.gt4.set_speed(1.0)
        assert st["car_count"] == 3, f"expected 3 cars, got {st['car_count']}"

    @classmethod
    def tearDownClass(cls) -> None:
        cls.inst.close()

    def tearDown(self) -> None:
        try:
            self.gt4.resume()
            self.gt4.clear_inputs()
            self.gt4.clear_camera()
        except Exception:
            pass

    def test_01_direct_race_telemetry_and_screenshot(self) -> None:
        st = self.gt4.get_race_state()
        self.assertTrue(st["in_race"])
        self.assertEqual(st["car_count"], 3)
        self.assertEqual(st.get("course_code"), "tsukuba")
        self.assertGreater(st["course_length"], 1800.0)
        self.assertLess(st["course_length"], 2300.0)
        self.assertGreater(st.get("conductor_addr", 0), 0x00100000)
        self.assertGreater(st.get("race_org_addr", 0), 0x00100000)
        self.assertGreater(st.get("race_base_addr", 0), 0x00100000)
        self.assertGreaterEqual(st.get("phys_div", 0), 1)
        for i, car in enumerate(st["cars"]):
            self.assertEqual(car["index"], i)
            self.assertGreater(car.get("addr", 0), 0x00100000)
            self.assertTrue(car.get("car_name"), f"car {i} missing car_name")
            self.assertEqual(len(car["pos"]), 3)
            self.assertIn("hold_timer", car)
            self.assertIn("auto_mode", car)
            self.assertIn("throttle_effective", car)
            self.assertIn("abs_level", car)
            self.assertIn("tcs_level", car)
            self.assertIn("v_long", car)
            self.assertIn("rpm_idle", car)
            self.assertTrue(any(w["ground"] for w in car["wheels"]), f"car {i} has no wheel on ground")
            for wh in car["wheels"]:
                self.assertIn("spin_speed", wh)
                self.assertIn("load", wh)
                self.assertIn("fx", wh)

        # Verify guest pointer readback works directly with read_mem()!
        car0_addr = st["cars"][0]["addr"]
        raw_speed = self.gt4.read_mem(car0_addr + 0x640, 4)
        self.assertEqual(len(raw_speed), 4)

        png, w, h = self.gt4.screenshot()
        self.assertGreaterEqual(w, 320)
        self.assertGreaterEqual(h, 200)
        assert_non_black_png(png)

    def test_02_pause_step_and_snapshot_restore(self) -> None:
        # Teleport to a rolling state so cars are moving and countdown is irrelevant.
        self.gt4.teleport_car(car=0, distance=150.0, lane=-1, speed=20.0)
        self.gt4.pause()
        st0 = self.gt4.get_race_state()
        step0 = st0["race_step"]
        time.sleep(0.25)
        st_still = self.gt4.get_race_state()
        self.assertEqual(st_still["race_step"], step0, "race_step moved while paused")

        self.gt4.save_snapshot("snap_test")
        pos0 = list(st_still["cars"][0]["pos"])
        clock0 = st_still["race_clock_ms"]

        self.gt4.set_car_control(car=0, throttle=1.0, steer=0.0)
        st_after = self.gt4.step(30, include_state=True)
        self.assertEqual(st_after["race_step"], step0 + 30)
        pos_after = st_after["cars"][0]["pos"]
        moved = math.hypot(pos_after[0] - pos0[0], pos_after[2] - pos0[2])
        self.assertGreater(moved, 4.0, f"car barely moved over 30 stepped frames ({moved:.2f}m)")

        # Restore snapshot and verify state snaps back cleanly.
        self.gt4.load_snapshot("snap_test")
        st_restored = self.gt4.get_race_state()
        pos_r = st_restored["cars"][0]["pos"]
        err = math.hypot(pos_r[0] - pos0[0], pos_r[2] - pos0[2])
        self.assertLess(err, 0.05, f"snapshot restore position error too large ({err:.3f}m)")
        self.assertEqual(st_restored["race_clock_ms"], clock0)
        self.gt4.resume()

    def test_03_live_car_control(self) -> None:
        self.gt4.pause()
        self.gt4.teleport_car(car=0, distance=200.0, lane=-1, speed=12.0)
        self.gt4.teleport_car(car=1, distance=240.0, lane=-1, speed=15.0)

        # Accelerate car 0 straight and brake car 1 (an AI car!) to a halt.
        self.gt4.set_car_control(car=0, throttle=1.0, steer=0.0, brake=0.0)
        self.gt4.set_car_control(car=1, throttle=0.0, steer=0.0, brake=1.0)
        st1 = self.gt4.step(90, include_state=True)
        # Ford Ka (60 hp) accelerates from 12.0 m/s to ~14.3 m/s over 1.5s at full throttle.
        self.assertGreater(st1["cars"][0]["speed"], 13.8, "car 0 failed to accelerate under throttle")
        self.assertLess(st1["cars"][1]["speed"], 5.0, "AI car 1 failed to brake under override")

        # Steer car 0 right (+0.7) and confirm yaw turns negative (GT4 +yaw is CCW/left).
        yaw_before = st1["cars"][0]["yaw"]
        self.gt4.set_car_control(car=0, throttle=0.6, steer=0.7, brake=0.0)
        st2 = self.gt4.step(30, include_state=True)
        dyaw = math.atan2(math.sin(st2["cars"][0]["yaw"] - yaw_before), math.cos(st2["cars"][0]["yaw"] - yaw_before))
        self.assertLess(dyaw, -0.05, f"steering right (+0.7) should turn yaw negative (dyaw={dyaw:.3f})")

        # Brake car 0 and verify deceleration.
        v_before = st2["cars"][0]["speed"]
        self.gt4.set_car_control(car=0, throttle=0.0, steer=0.0, brake=1.0)
        st3 = self.gt4.step(45, include_state=True)
        self.assertLess(st3["cars"][0]["speed"], v_before - 4.0, "car 0 failed to brake")
        self.gt4.resume()

    def test_04_teleport_cars_track_and_world(self) -> None:
        course = self.gt4.sample_course_spline(lane=-1, step_m=10.0)
        pts = course["points"]
        self.assertGreater(len(pts), 150)

        # Teleport car 0 to d=500m and car 1 to d=530m with lateral offset +2.5m.
        self.gt4.pause()
        self.gt4.teleport_car(car=0, distance=500.0, lane=-1, speed=22.0)
        self.gt4.teleport_car(car=1, distance=530.0, lane=-1, lateral_offset=2.5, speed=18.0)
        st = self.gt4.step(2, include_state=True)

        p500 = min(pts, key=lambda p: abs(p["d"] - 500.0))
        c0 = st["cars"][0]
        d0 = math.hypot(c0["pos"][0] - p500["x"], c0["pos"][2] - p500["z"])
        self.assertLess(d0, 8.0, f"car 0 teleported too far from d=500m ({d0:.2f}m)")
        self.assertGreater(c0["speed"], 18.0)
        self.assertTrue(any(w["ground"] for w in c0["wheels"]))

        # World-coordinate teleport for car 2 using point at d=800m.
        p800 = min(pts, key=lambda p: abs(p["d"] - 800.0))
        self.gt4.teleport_car(car=2, x=p800["x"], y=p800["y"], z=p800["z"], heading=p800["heading"], speed=15.0)
        st2 = self.gt4.step(2, include_state=True)
        c2 = st2["cars"][2]
        d2 = math.hypot(c2["pos"][0] - p800["x"], c2["pos"][2] - p800["z"])
        self.assertLess(d2, 6.0, f"car 2 world teleport missed target ({d2:.2f}m)")
        self.gt4.resume()

    def test_05_custom_spline_following(self) -> None:
        course = self.gt4.sample_course_spline(lane=-1, step_m=10.0)
        custom_spline = self.gt4.offset_spline(course["points"], lateral_offset_m=1.2, speed=20.0)

        self.gt4.pause()
        self.gt4.teleport_car(car=0, distance=100.0, lane=-1, speed=14.0)
        # Park AI cars far away so they don't block car 0 on the spline test.
        self.gt4.teleport_car(car=1, distance=1200.0, lane=-1, speed=0.0)
        self.gt4.teleport_car(car=2, distance=1300.0, lane=-1, speed=0.0)
        self.gt4.set_spline(custom_spline, car=0, loop=True, max_speed=22.0, max_lat_accel=7.0)

        start_pos = self.gt4.get_car(0)["pos"]
        max_cte = 0.0
        for block in range(10):  # 300 frames = 5.0 seconds
            st = self.gt4.step(30, include_state=True)
            c0 = st["cars"][0]
            self.assertIn("spline", c0)
            self.assertTrue(c0["spline"]["active"])
            if block >= 2:  # after initial 1s merge onto the 1.2m offset
                max_cte = max(max_cte, abs(c0["spline"]["cte"]))

        end_pos = st["cars"][0]["pos"]
        traveled = math.hypot(end_pos[0] - start_pos[0], end_pos[2] - start_pos[2])
        self.assertGreater(traveled, 55.0, f"spline follower barely advanced ({traveled:.1f}m)")
        self.assertLess(max_cte, 3.5, f"spline lateral error too high ({max_cte:.2f}m)")
        self.gt4.clear_spline(0)
        self.gt4.resume()

    def test_06_free_camera_and_hot_race_switch(self) -> None:
        c0 = self.gt4.get_car(0)
        x, y, z = c0["pos"]
        self.gt4.set_camera(eye=[x + 6.0, y + 8.0, z + 6.0], target=[x, y + 0.5, z], fov=55.0)
        time.sleep(0.15)
        cam = self.gt4.get_camera()
        self.assertTrue(cam.get("override_active"))
        self.assertTrue(cam.get("has_view"))
        self.assertTrue(cam.get("has_proj"))
        self.assertAlmostEqual(cam["eye"][0], x + 6.0, delta=0.5)
        self.assertAlmostEqual(cam["eye"][1], y + 8.0, delta=0.5)
        self.assertAlmostEqual(cam["eye"][2], z + 6.0, delta=0.5)
        self.assertAlmostEqual(cam["fov_deg"], 55.0, delta=1.5)
        png, w, h = self.gt4.screenshot()
        assert_non_black_png(png)
        self.gt4.clear_camera()

        # Verify perf stats, structured events, kernel threads, lossless log cursor, input readback,
        # in-process flight recorder (ring + JSONL), and GT4Instance.collect_diagnostics()!
        perf = self.gt4.get_perf_stats()
        self.assertGreater(perf["render_frames"], 0)
        self.assertGreater(perf["phys_step_samples"], 0)
        self.assertGreater(perf["phys_step_mean_us"], 0.0)
        self.assertGreater(perf["output_width"], 0)
        self.assertGreater(perf["last_prims"], 0)

        evs = self.gt4.get_events()
        self.assertGreater(evs["next_seq"], 0)
        self.assertTrue(any(e["tag"] == "race" for e in evs["events"]), f"no 'race' event in {evs['events']}")

        thr = self.gt4.get_threads()
        self.assertGreater(len(thr["threads"]), 0)
        self.assertGreater(thr["vsyncs"], 0)

        lg1 = self.gt4.get_logs_since(since=0, lines=50, filter="race")
        self.assertGreater(lg1["next_seq"], 0)
        self.assertGreater(len(lg1["entries"]), 0)
        lg2 = self.gt4.get_logs_since(since=lg1["next_seq"], lines=50)
        self.assertTrue(all(e["seq"] > lg1["next_seq"] for e in lg2["entries"]))

        inp = self.gt4.get_input_state()
        self.assertIn("pad", inp)
        self.assertIn("mouse", inp)
        self.assertIn("wheel", inp)

        # Flight recorder: in-memory ring + JSONL file streaming
        rec_file = self.inst.work_dir / "trace.jsonl"
        self.gt4.pause()
        self.gt4.start_recording(path=rec_file, every_n=2, max_frames=20, ring_capacity=200, clear_ring=True)
        self.gt4.step(20, include_state=False)
        rec_stop = self.gt4.stop_recording()
        self.assertGreaterEqual(rec_stop["frames_written"], 8)
        self.assertTrue(rec_file.is_file())
        rec_lines = [json.loads(line) for line in rec_file.read_text(encoding="utf-8").splitlines() if line.strip()]
        self.assertGreaterEqual(len(rec_lines), 8)
        self.assertEqual(rec_lines[0]["course_code"], "tsukuba")
        hist = self.gt4.get_history(last_n=50, compact=True)
        self.assertGreaterEqual(hist["count"], 18)
        self.gt4.resume()

        diag = self.inst.collect_diagnostics(log_tail=20, include_history=5)
        self.assertIsNone(diag["returncode"])
        self.assertIn("perf", diag)
        self.assertIn("threads", diag)
        self.assertIn("events", diag)
        self.assertGreater(len(diag.get("log_tail", [])), 0)

        # Hot-switch to Autumn Ring Mini ("mini") without restarting gt4pc.exe!
        self.gt4.set_speed(4.0)
        st2 = self.gt4.launch_race(course="mini", car="ka_01", grid_cars=2, skip_countdown=True, wait=True, timeout=60.0)
        self.gt4.set_speed(1.0)
        self.assertTrue(st2["in_race"])
        self.assertEqual(st2["car_count"], 2)
        self.assertEqual(st2.get("course_code"), "mini")
        self.assertLess(st2["course_length"], 1600.0, f"expected Autumn Ring Mini (<1600m), got {st2['course_length']}")


class TestAutonomousMenuNavigationE2E(unittest.TestCase):
    """Boots normally into menus (no direct_race), inspects UI tree, and navigates autonomously to a race."""

    def test_navigate_menus_to_race(self) -> None:
        with gt4_auto.GT4Instance.launch(
            hidden=True,
            speed=2.0,
            movie_cut=3.0,
            physics_hz=60,
            clock_seed=7,
        ) as gt4:
            # Wait for the first UI screen (CheckRoot / EntryRoot) to appear with named widgets.
            ui = gt4.wait_for_ui(timeout=30.0, min_widgets=3)
            self.assertTrue(ui.get("ui_active"), "UI never became active")
            named = [w["text"] for w in ui.get("widgets", []) if w.get("text")]
            self.assertGreater(len(named), 0, "expected named GT4 UI widgets in get_ui_state()")

            # Closed-loop autonomous navigation from brand-new save boot all the way into a live race:
            #   CheckRoot -> EntryRoot (enter driver name via focus/pad) -> ExplainRoot -> MovieRoot
            #   -> TopRoot (Arcade -> SingleRace) -> CategoryRoot -> CourseRoot -> MakerRoot -> CarRoot
            #   -> ArcadeRoot (Start) -> Live Race!
            nav_deadline = time.monotonic() + 60.0
            entered_race = False
            typed_letter = False
            seen_screens = set()
            while time.monotonic() < nav_deadline:
                st = gt4.get_race_state()
                if st.get("in_race") and st.get("race_step", 0) >= 1 and st.get("car_count", 0) >= 1:
                    entered_race = True
                    break
                ui = gt4.get_ui_state()
                root = gt4.root_screen(ui)
                if root:
                    seen_screens.add(root)
                foc_w = gt4.focused_widget(ui)
                foc = foc_w.get("text") if foc_w else None

                if root == "EntryRoot":
                    if not typed_letter:
                        if foc == "key_enter":
                            gt4.tap("left", duration=0.05, wait=True)
                            time.sleep(0.1)
                        else:
                            gt4.tap("cross", duration=0.06, wait=True)
                            typed_letter = True
                            time.sleep(0.2)
                    else:
                        if foc != "key_enter":
                            ke = gt4.find_widgets(name="key_enter", visible=True, ui_state=ui)
                            if ke:
                                gt4.focus_widget(ke[0]["addr"])
                                time.sleep(0.12)
                                ui2 = gt4.get_ui_state()
                                fw2 = gt4.focused_widget(ui2)
                                if not fw2 or fw2.get("text") != "key_enter":
                                    gt4.tap("right", duration=0.05, wait=True)
                                    time.sleep(0.1)
                            else:
                                gt4.tap("right", duration=0.05, wait=True)
                                time.sleep(0.1)
                        else:
                            gt4.tap("cross", duration=0.06, wait=True)
                            time.sleep(0.35)
                    continue

                if root == "TopRoot":
                    arcade = gt4.find_widgets(name="Arcade", visible=True, ui_state=ui)
                    if arcade and foc not in ("Arcade", "SingleRace"):
                        gt4.focus_widget(arcade[0]["addr"])
                        time.sleep(0.1)

                gt4.tap("cross", duration=0.08, wait=True)
                time.sleep(0.22)

            self.assertTrue(entered_race, f"autonomous menu navigation did not reach a live race (saw {sorted(seen_screens)})")
            self.assertIn("TopRoot", seen_screens, f"expected to observe TopRoot (saw {sorted(seen_screens)})")
            self.assertIn("ArcadeRoot", seen_screens, f"expected to observe ArcadeRoot (saw {sorted(seen_screens)})")
            png, w, h = gt4.screenshot()
            assert_non_black_png(png)


class TestParallelInstancesE2E(unittest.TestCase):
    """Spawns two isolated headless gt4pc.exe instances concurrently on distinct ephemeral ports."""

    def test_two_concurrent_headless_instances(self) -> None:
        inst1 = gt4_auto.GT4Instance.launch(
            direct_race={"course": "tsukuba", "car": "ka_01", "grid_cars": 2},
            headless=True,
            speed=6.0,
            clock_seed=101,
        )
        try:
            inst2 = gt4_auto.GT4Instance.launch(
                direct_race={"course": "mini", "car": "ka_01", "grid_cars": 2, "skip_countdown": True},
                headless=True,
                speed=6.0,
                clock_seed=202,
            )
            try:
                self.assertNotEqual(inst1.client.port, inst2.client.port)
                st1 = inst1.client.wait_for_race(timeout=60.0, min_cars=2)
                st2 = inst2.client.wait_for_race(timeout=60.0, min_cars=2)
                self.assertGreater(st1["course_length"], 1800.0)
                self.assertLess(st2["course_length"], 1600.0)
            finally:
                inst2.close()
        finally:
            inst1.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
