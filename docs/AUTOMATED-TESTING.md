# Automated Testing & Autonomous Agent Control

GT4 ReGPU (retail x64 build, `gt4pc.exe`) includes an opt-in localhost TCP automation server, game-side
telemetry/control hooks, a zero-dependency Python SDK (`tools/gt4_auto.py`), and a tiered automated test
suite (`tests/automation/`).

It is designed so an autonomous agent (or developer) can test menus, gameplay, physics, AI, camera,
rendering, and performance **with zero manual interaction and minimal wasted wall-clock time**:

- Navigate menus autonomously via live UI widget-tree introspection (`get_ui_state`) and closed-loop input
- Spawn an isolated `gt4pc.exe` straight into any race (custom course, car, opponents, grid count, start type, instant `skip_countdown`)
- Hot-switch races inside an existing process without restarting `gt4pc.exe`
- Drive any car `0..N-1` (human or AI) with direct analog controls or a virtual Driving Force Pro wheel
- Sample GT4's course splines and make any car follow arbitrary custom splines in real time
- Teleport cars anywhere on the track (by track `distance`/`lane`/`lateral_offset` or world `x/y/z/heading`, with initial velocity)
- Pause, single-step `N` exact 60 Hz frames, and save/restore full `DynamicsConductor` state snapshots
- Capture on-demand PNG screenshots, control/read back the camera, stream lossless logs/events/EE threads/GPU+physics perf stats, record per-frame JSONL traces, and inspect raw guest RAM

When `GT4_CONTROL_PORT` is unset, the automation server does not start and all game-side hooks short-circuit
with zero runtime overhead.

---

## Quickstart

### Run the full test suite

```bash
# C++ unit tests + Python mock SDK tests + Linux build tests + 8 live E2E tests (~32 s)
bash tests/automation/run_all.sh

# Host-only unit/mock/build tests (< 1 s, no game launch)
bash tests/automation/run_all.sh --unit-only

# Single E2E test class or method
python3 tests/automation/test_e2e_automation.py TestRaceAutomationE2E.test_05_custom_spline_following -v
```

### Spawn & control a race from Python (`tools/gt4_auto.py`)

```python
import sys
sys.path.insert(0, "tools")
import gt4_auto

with gt4_auto.GT4Instance.launch(
    direct_race={
        "course": "tsukuba",
        "car": "ka_01",
        "opponents": ["today_g_85", "midget2_d_type_98"],
        "grid_cars": 3,
        "start_type": "standing",
        "skip_countdown": True,
    },
    hidden=True,       # real GPU rendering without stealing focus (use headless=True if no screenshots needed)
    speed=4.0,         # fast-forward boot/load
    physics_hz=60,
    clock_seed=42,
) as gt4:
    st = gt4.wait_for_race(timeout=60.0, min_cars=3)
    gt4.set_speed(1.0)
    gt4.pause()
    gt4.teleport_car(car=0, distance=500.0, lane=-1, speed=20.0)
    gt4.set_car_control(car=0, throttle=1.0, steer=0.25)
    after = gt4.step(60, include_state=True)
    png, w, h = gt4.screenshot("out.png")
```

### CLI usage (connecting to a running instance)

```bash
GT4_CONTROL_PORT=19404 ./gt4pc.exe   # or via Proton/Wine
python3 tools/gt4_auto.py --port 19404 status
python3 tools/gt4_auto.py --port 19404 race-state
python3 tools/gt4_auto.py --port 19404 perf
python3 tools/gt4_auto.py --port 19404 camera
python3 tools/gt4_auto.py --port 19404 events
python3 tools/gt4_auto.py --port 19404 threads
python3 tools/gt4_auto.py --port 19404 screenshot frame.png
python3 tools/gt4_auto.py --port 19404 teleport --car 0 --distance 500 --speed 25
python3 tools/gt4_auto.py --port 19404 launch-race mini --car ka_01 --grid 2
```

---

## Efficiency Playbook for Agents

To keep automated test loops as fast as possible:

1. **Skip menus whenever you aren't testing menus.** Use `direct_race={..., "skip_countdown": True}` with
   `speed=4.0`..`6.0` during boot, then drop to `set_speed(1.0)` once `wait_for_race()` returns. Boot to
   driving on Tsukuba takes ~3–4 seconds.
2. **Reuse one instance across scenarios.** Call `launch_race(course=..., wait=True)` to hot-switch tracks
   or grids in ~2–3 seconds without restarting Wine/Proton or rebuilding D3D12 pipelines.
3. **Use `pause()` + `save_snapshot()` + `step(N)` + `load_snapshot()`** for fast, deterministic A/B
   experiments on a corner, collision, or physics fix. Stepping 60 frames under lockstep takes a fraction of
   a second and restores exact `DynamicsConductor` memory in < 1 ms.
4. **Pick the lightest render mode that fits the test:**
   - `headless=True` (`GT4_HEADLESS=1`): no GPU/window — fastest for pure physics, AI, spline, and parallel
     multi-instance sweeps. Screenshots are unavailable in headless mode.
   - `hidden=True` (`GT4_HIDDEN=1`): full D3D12 GPU rendering in a hidden window — supports `screenshot()`,
     `get_camera()`, and visual checks without popping up windows or stealing input focus.
5. **Run independent suites in parallel.** `GT4Instance.launch()` isolates `gt4.ini`, `memcard/`,
   `gt4.log`, `gt4_shaders64.cache`, and binds an OS-assigned ephemeral port (`GT4_CONTROL_PORT=0`).
6. **Use the in-process flight recorder (`start_recording` / `get_history`)** instead of polling
   `get_race_state` every frame over TCP. The engine automatically records the last 600 race frames (10 s
   at 60 Hz) in RAM and can stream every `N`-th frame directly to a `.jsonl` file with zero TCP overhead.
7. **Always capture diagnostics on failure.** Call `inst.collect_diagnostics()` or
   `inst.dump_diagnostics("failure.json")` in `except` / `tearDown` to capture exit code, `gt4.log` tail,
   structured events, perf stats, EE thread dump, input state, camera, race/UI state, and recent frame
   history in one call.

---

## Architecture & File Map

| Layer | File | Responsibility |
|---|---|---|
| Pure C++ core | `src/host/automation_core.h` | Dependency-free JSON parser/serializer (`auto_json`), Base64 (`auto_b64`), Pure Pursuit + Stanley hybrid + curvature-limited speed spline controller (`auto_spline::Controller`). Host-compilable & unit-tested natively. |
| TCP server | `src/host/automation.h`, `src/host/automation.cpp` | Localhost `127.0.0.1` newline-delimited JSON RPC server, lockstep gate, command queues, flight recorder, `GT4_DIRECT_RACE_SPEC` loader. |
| PNG encoder | `src/host/png.h`, `src/host/png.cpp` | In-memory PNG encoding (`EncodePng`) shared by on-demand screenshots and file writes. |
| Race runtime | `src/game/runtime/auto_race.c` | Multi-car telemetry (all `0..N-1` cars, wheels, aids, guest pointers), lockstep pre/post hooks, `teleport_car`, `skip_countdown`, `set_car_ai`, `sample_course_spline`, `DynamicsConductor` snapshot save/restore, per-car control injection, clean hot-exit. |
| Race hooks | `src/game/override/race/RaceBase/RaceBase__updateRace.cpp`, `src/game/override/race/DynamicsConductor_DynamicsConductorBattle2P/func_0034DB30.cpp`, `src/game/runtime/grid_ext.c` | Step gate, per-car control override immediately after `func_00349FD0`, extended-grid snapshot buffer. |
| Direct race | `src/game/override/startup/unit_00101400/func_0010B290.c`, `func_001119A0.cpp`, `src/hal/game.cpp` | Generalized direct-race setup (custom opponents, grid count, mode, start type, camera) and hot race exit. |
| UI introspection | `src/game/runtime/ui_rootwindow.c`, `src/game/runtime/ui_natives.c`, `src/game/override/race/unit_003EB740/func_003EBF40.cpp` | Live widget tree (symbol names via `HSymID__GetName`, rects, visibility, focus), `focus_widget` injection, race pause-menu nodes. |
| Input & clock | `src/hal/iop_pad.cpp`, `src/host/presenter.cpp`, `src/host/wheel.cpp`, `src/hal/kernel.cpp` | Live pad, char queue, virtual mouse, virtual Driving Force Pro wheel, dynamic `set_speed`, EE thread snapshot (`GetKernelSnapshot`). |
| Camera & perf | `src/hal/look_camera.cpp`, `src/hal/chase_camera.cpp`, `src/host/gs_renderer.cpp`, `src/host/presenter.cpp`, `src/hal/phys_trace.cpp`, `src/host/events.cpp`, `src/host/log.cpp` | Free-cam override & live matrix readback, GS/GPU/VRAM/FPS/physics-step stats, structured event ring, cursor-based log streaming, `GT4_SHADER_CACHE_FILE`. |
| Python SDK & CLI | `tools/gt4_auto.py` | `GT4Instance` (Linux Proton/Wine & Windows process/prefix isolation, `d3dcompiler_47.dll` wiring, `collect_diagnostics`) + `GT4Client` + CLI. |
| Tests | `tests/automation/run_all.sh`, `run_unit.sh`, `test_automation_unit.cpp`, `test_gt4_auto.py`, `test_e2e_automation.py` | C++ core unit tests (29 checks), mock TCP SDK tests, and live E2E suite (8 scenarios). |

---

## Environment Variables

| Variable | Effect |
|---|---|
| `GT4_CONTROL_PORT=<port>` | Enables the TCP automation server on `127.0.0.1:<port>`. Use `0` for an OS-assigned ephemeral port. |
| `GT4_CONTROL_PORT_FILE=<path>` | Writes the bound TCP port number to `<path>` once listening (used with `GT4_CONTROL_PORT=0`). |
| `GT4_DIRECT_RACE_SPEC=<json or @file>` | Queues one or more direct-race JSON specs at boot (works even without `GT4_CONTROL_PORT`). |
| `GT4_SHADER_CACHE_FILE=<path>` | Overrides the D3D12 shader cache file path for multi-instance isolation. |
| `GT4_HIDDEN=1` | Runs with a real GPU swap chain in a hidden window (screenshots enabled, no focus steal). |
| `GT4_HEADLESS=1` | Runs without GPU rendering or window creation (fastest for physics/AI/parallel runs; screenshots disabled). |
| `GT4_SPEED=<mult>` | Initial PS2 clock multiplier (can be changed live via `set_speed`). |
| `GT4_CLOCK=<seed>` | Deterministic clock seed for reproducible runs. |
| `GT4_INI=<path>`, `GT4_MEMCARD=<dir>`, `GT4_LOG_DIR=<dir>`, `GT4_LOG_SYNC=1` | Per-instance config, memory card, and synchronous log isolation (configured automatically by `GT4Instance.launch`). |

---

## TCP JSON RPC Reference

Protocol: one JSON object per line (`\n`-terminated) on `127.0.0.1:<port>`. Optional `"id"` field is echoed
back in the response. Every response includes `"ok": true` or `{"ok": false, "error": "..."}`.

### Lifecycle & Clock

| `cmd` | Parameters | Returns |
|---|---|---|
| `ping` | — | `{"ok": true, "pong": true}` |
| `status` | — | `version`, `build`, `port`, `game_seconds`, `frame_seconds`, `vsyncs`, `driving`, `race_mode`, `speed`, `in_race`, `race_generation`, `race_step`, `countdown`, `paused`, `car_count`, `project`, `last_page`, `last_mode` |
| `set_speed` | `speed` (`0.05..50.0`, `0` = reset to default) | `speed` |
| `quit` | — | Flushes logs and exits `gt4pc.exe` cleanly |

### Menu Navigation & Live Input

| `cmd` | Parameters | Returns |
|---|---|---|
| `get_ui_state` | — | `ui_active`, `driving`, `race_mode`, `project`, `last_page`, `last_mode`, `root_window`, `focused_widget`, `hovered_widget`, `pointer_shown`, `cursor: [x, y]`, `widgets: [{addr, parent, vtable, x, y, w, h, visible, enabled, focused, text?}]`, `race_menu_active`, `race_menu: [{addr, x, y, current}]` |
| `focus_widget` | `addr` | Requests focus on `addr` on the next root-window update |
| `click_widget` | `addr`, `duration=0.14` | Moves virtual mouse to widget center in `640×480` UI space and left-clicks |
| `tap` | `button` or `buttons: [...]`, `duration=0.18`, `wait=true` | Presses DualShock 2 button(s) (`select`, `l3`, `r3`, `start`, `up`, `right`, `down`, `left`, `l2`, `r2`, `l1`, `r1`, `triangle`, `circle`, `cross`, `square`) for `duration` game seconds |
| `set_input` | `buttons?`, `mask?`, `lx?`, `ly?`, `rx?`, `ry?` (`-1..+1`), `l2?`, `r2?` (`0..1`), `duration?`, `frames?`, `replace=false`, `clear=false` | Holds or clears live pad override |
| `set_mouse` | `u?`, `v?` (`0..1`), `left?`, `right?`, `middle?`, `click?`, `duration=0.12`, `active=true` | Controls virtual PC mouse (works hidden/headless) |
| `type_text` | `text` | Enqueues ASCII characters into GT4's USB keyboard input queue |
| `set_wheel` | `steer` (`-1..+1`), `throttle`/`brake`/`handbrake` (`0..1`), `gear=-1`, `buttons=0`, `hat=255`, `active=true` | Overrides virtual Driving Force Pro wheel |
| `clear_inputs` | — | Clears all pad, mouse, wheel, car-control, and spline overrides |
| `get_input_state` | — | Current effective `pad`, `mouse`, and `wheel` override states + `char_queue_len` |

### Direct Race & Hot Switching

| `cmd` | Parameters | Returns |
|---|---|---|
| `launch_race` | `course="nurburgring"`, `car="ka_01"`, `opponents?`, `grid_cars=0`, `race="sample_entry_6"`, `mode="single_race"`, `camera=2`, `laps=0`, `start_type?` (`"game"`\|`"rolling"`\|`"standing"`), `skip_countdown=false`, `exit_current=true` | Queues race spec and cleanly exits current race if `exit_current=true`. In Python, `launch_race(..., wait=True)` waits on monotonic `race_generation` so it never returns stale frames from the previous race. |
| `skip_countdown` | `timeout_ms=5000` | Immediately finishes the 3-2-1 countdown (`race+0xBC`), clears per-car grid holds (`COUNTDOWN`, `m4BA`, `m4BC`, `m467`), and fires GT4's green-light start event |

### Car Control, AI & Custom Splines

| `cmd` | Parameters | Returns |
|---|---|---|
| `set_car_control` | `car=0`, `steer` (`-1` left .. `+1` right), `throttle`/`brake`/`handbrake` (`0..1`), `boost=false`, `gear?`, `active=true`, `clear_spline=true` | Directly overrides physics inputs for any entrant `0..N-1` (human or AI) every 60 Hz step |
| `set_car_ai` | `car=0`, `mode?` (`"human"`\|`"bspec"`\|`"ai"`), `lane?`, `bspec_cmd?`, `bspec_arg=0` | Switches driver mode, AI target lane (`func_004639E0`), or sends B-Spec command |
| `sample_course_spline` | `lane=-1`, `step_m=10.0`, `timeout_ms=5000` | Samples GT4's own runway spline (`func_0034C5E0`) into `course_length` + `points: [{d, x, y, z, heading, point_id}]` in world coordinates |
| `set_spline` | `car=0`, `points: [[x,y,z(,speed)] or {x,y,z,speed?}]`, `loop=true`, `max_speed=40`, `min_speed=3`, `max_lat_accel=8.5`, `max_brake_decel=9.0`, `lookahead_min=4.5`, `lookahead_gain=0.45`, `lookahead_max=25`, `wheelbase=2.6`, `max_steer_rad=0.55`, `k_stanley=1.8`, `stanley_weight=0.35`, `kp_throttle=0.35`, `kp_brake=0.4`, `stop_at_end=true` | Attaches real-time Pure Pursuit + Stanley hybrid + curvature-limited speed controller to any car |
| `clear_spline` | `car=-1` (`-1` = all cars) | Detaches spline controller(s) |

### Moving Cars Around the Track

| `cmd` | Parameters | Returns |
|---|---|---|
| `teleport_car` | `car=0`, either (`distance`, `lane=-1`, `lateral_offset=0`) OR (`x`, `y=0`, `z`, `heading=0`), plus optional `speed` (m/s), `lap`, `sync_sector=true`, `skip_countdown=true`, `timeout_ms=5000` | Relocates car on track with full ground/wheel/spatial-index rebuild (`func_003630C0`..`func_003F71A0`), sets velocity/RPM/gear (`func_00363868`), and syncs sector/lap |

### Deterministic Lockstep & Snapshots

| `cmd` | Parameters | Returns |
|---|---|---|
| `pause` | `timeout_ms=3000` | Pauses simulation and waits until the race thread is parked at the pre-step gate (`race_step` frozen) |
| `resume` | — | Resumes free-running simulation |
| `step` | `frames=1` (`1..6000`), `include_state=false`, `timeout_ms=15000` | Runs exactly `frames` simulation steps while paused and returns `race_step` (or full race state if `include_state=true`) |
| `save_snapshot` | `slot="default"`, `timeout_ms=5000` | Saves full `DynamicsConductor` (`0x10140` bytes) + extended-grid overflow pool to memory slot |
| `load_snapshot` | `slot="default"`, `timeout_ms=5000` | Restores `DynamicsConductor` + extended-grid pool from memory slot |

### Camera & Screenshots

| `cmd` | Parameters | Returns |
|---|---|---|
| `set_camera` | `eye: [x,y,z]`, `target: [x,y,z]`, `up: [0,1,0]`, `fov=0` (deg; `0` keeps game FOV) | Overrides view (and optional projection FOV) matrix |
| `clear_camera` | — | Restores GT4's own camera |
| `get_camera` | — | `override_active`, `has_view`, `has_proj`, `camera_kind`, `eye`, `forward`, `target`, `up`, `fov_deg`, `aspect`, `view[16]`, `proj[16]` |
| `screenshot` | `source="target"`\|`"window"`, `alpha=false`, `path?`, `include_data=true`, `timeout_ms=10000` | Captures GPU frame as PNG (`width`, `height`, `png_base64`, optional `path`) |

### Telemetry, Diagnostics & Memory

| `cmd` | Parameters | Returns |
|---|---|---|
| `get_race_state` | — | Full multi-car telemetry + race metadata + guest pointers (see schema below) |
| `get_perf_stats` | — | FPS, rendered pictures, GPU frame/wait ms, `gpu_pending`, `gpu_bound`, output resolution, `render_scale`, `last_prims`, `last_merged`, DXGI VRAM local/shared usage & budget, physics step µs (`last`/`mean`/`max`/`samples`), process virtual/physical RAM MB |
| `get_events` | `since=0` | `events: [{seq, tag, text, times, age_s}]`, `next_seq` from the structured event ring (`race`, `page`, `mode`, etc.) |
| `get_threads` | — | EE kernel snapshot: `current_tid`, `intc_mask`, `pending_intc`, `dmac_pending`, `vsyncs`, `clock_waits`, `clock_holds`, `sema_count`, `threads: [{id, status, status_name, priority, wait_type, wait_id, func, host_tid}]` |
| `get_logs` | `lines=200`, `since=0`, `filter=""` | `lines: [...]`, `entries: [{seq, line}]`, `next_seq` (lossless cursor over last 4,000 log lines) |
| `start_recording` | `path?`, `every_n=1`, `max_frames=0`, `ring_capacity=600`, `clear_ring=false` | Configures in-memory flight recorder and optional streaming JSONL file |
| `stop_recording` | — | Flushes & closes JSONL file; returns `path`, `frames_written`, `ring_frames` |
| `get_history` | `last_n=120`, `since_step=0`, `compact=true` | Returns buffered per-frame race history (`count`, `frames: [...]`) |
| `read_mem` | `addr`, `size=4` (`1..65536`) | `data_base64` (plus `u32` & `f32` when `size == 4`) from guest RAM |
| `write_mem` | `addr`, one of `data_base64` / `u32` / `f32` | Writes raw bytes into guest RAM |

---

## Telemetry Schema (`get_race_state`)

Top-level fields:
- Race timing & state: `in_race`, `race_generation`, `paused`, `race_step`, `race_clock_ms`, `run_mode`, `countdown`, `total_laps`, `course_length`, `car_count`
- Race identity & engine config: `course_code`, `race_label`, `start_type_used`, `phys_div`, `phys_ai_div`
- Guest RAM pointers (for direct `read_mem`/`write_mem`): `race_base_addr`, `race_org_addr`, `conductor_addr`

Per-car fields (`cars[i]`):
- Identity & pointer: `index`, `addr` (`Entrant*`), `car_name`, `driver_kind` (`0` human, `1` B-Spec, `2` AI), `drivetrain` (`0` FR, `1` FF, `2` 4WD/other), `layout_raw`
- Race standing & lap timing: `rank`, `lap`, `sector`, `course_v`, `lap_start_ms`, `current_lap_ms`
- Hold / start / aid state flags: `hold_timer` (`m4BA`), `active_hold` (`m4BC`), `auto_mode` (`m467`), `car_countdown`, `shift_state`, `tcs_state`
- Kinematics: `pos: [x, y, z]`, `vel: [vx, vy, vz]`, `speed`, `v_long`, `v_lat`, `a_long`, `a_lat`, `pitch`, `roll`, `yaw`, `yaw_rate`, `pitch_rate`, `roll_rate`
- Powertrain & controls: `gear`, `rpm`, `rpm_max`, `rpm_idle`, `throttle`, `throttle_effective`, `brake`, `handbrake`, `steer`, `abs_level`, `tcs_level`, `fuel`, `fuel_max`, `boost`
- Wheels (`wheels[0..3]`): `ground`, `surface`, `press`, `slip_along`, `grip`, `spin_speed`, `steer_angle`, `load`, `fx`, `fy`
- Active spline telemetry (present when `set_spline` is attached): `spline: {active, cte, heading_err, target_speed, closest_index, finished, steer, throttle, brake}`

---

## GT4 Coordinates, Signs & Course Codes

- **World coordinates (`car["pos"]`, `set_spline`, `teleport_car(x,y,z)`, `set_camera`)**: right-handed Y-up `(x, y_up, z)`.
- **Yaw (`car["yaw"]`)**: `forward = (-sin(yaw), -cos(yaw))`, `right = (cos(yaw), -sin(yaw))`. Positive `yaw` rotates counter-clockwise (left).
- **Steering (`set_car_control`, `car["steer"]`, `set_spline`)**: **`+1.0` = steer right** (decreases `yaw`), **`-1.0` = steer left** (increases `yaw`). `auto_race.c` converts automatically to GT4's internal control packet sign.
- **Common valid GT4 course codes** (full list in `src/host/discord.cpp`):
  - Short/fast tracks: `tsukuba` (~2115 m), `mini` (Autumn Ring Mini, ~1285 m), `kashiwa` (Motorland), `oval` (Motegi Super Speedway)
  - Full circuits: `nurburgring`, `autumn`, `deepforest`, `trialmt`, `highspeedring`, `suzuka`, `laguna`, `sarthe`, `midfield`, `apricot`, `grandvalley`, `route5`, `akasaka`, `newyork`, `seattle`, `montecarlo`
  - Dirt & snow (2-car grid cap): `grandcanyon`, `icerace`, `nursnow`, `yosemite_dirt`, `smtsouth`, `tahiti_maze`
  - **Note**: GT4 silently falls back to `tsukuba` if given an unrecognized course code (e.g. `"autumn_mini"` instead of `"mini"`). Assert `st["course_code"] == expected` in tests!

---

## Recipes

### 1. Autonomous Menu Navigation (Cold Boot → Live Race)

```python
with gt4_auto.GT4Instance.launch(hidden=True, speed=2.0, movie_cut=3.0) as gt4:
    ui = gt4.wait_for_ui(timeout=30.0, min_widgets=3)
    typed_name = False
    while True:
        if gt4.get_race_state().get("in_race"):
            break
        ui = gt4.get_ui_state()
        root = gt4.root_screen(ui)
        foc = (gt4.focused_widget(ui) or {}).get("text")
        if root == "EntryRoot":  # fresh memcard driver-name keyboard
            if not typed_name:
                gt4.tap("left" if foc == "key_enter" else "cross", duration=0.06)
                if foc != "key_enter":
                    typed_name = True
            else:
                gt4.tap("cross" if foc == "key_enter" else "right", duration=0.06)
            continue
        gt4.tap("cross", duration=0.08)
```

### 2. Custom Spline Following on an Offset Racing Line

```python
course = gt4.sample_course_spline(lane=-1, step_m=10.0)
offset_line = gt4.offset_spline(course["points"], lateral_offset_m=1.2, speed=20.0)
gt4.pause()
gt4.teleport_car(car=0, distance=150.0, lane=-1, speed=15.0)
gt4.set_spline(offset_line, car=0, loop=True, max_speed=22.0, max_lat_accel=7.0)
for _ in range(10):
    st = gt4.step(30, include_state=True)
    print(st["cars"][0]["speed"], st["cars"][0]["spline"]["cte"])
```

### 3. Fast Diagnostic Dump on Failure

```python
inst = gt4_auto.GT4Instance.launch(direct_race={"course": "tsukuba", "car": "ka_01", "skip_countdown": True})
try:
    gt4 = inst.client
    gt4.wait_for_race()
    # ... run test ...
except Exception:
    inst.dump_diagnostics("failure_diag.json")  # log tail, events, perf, threads, race/UI/camera, history
    raise
finally:
    inst.close()
```

---

## Troubleshooting

- **Linux Proton / Wine `d3dcompiler_47.dll`**: `GT4Instance.launch()` automatically symlinks `gt4pc.exe` and
  Microsoft's x64 `d3dcompiler_47.dll` (from `tools/d3dcompiler/x64/` or `app/`) into the temp `bin/`
  folder and sets `WINEDLLOVERRIDES=d3dcompiler_47=n`. If running manually, keep Microsoft's x64 DLL beside
  `gt4pc.exe`.
- **`screenshot` returns an error in headless mode**: `GT4_HEADLESS=1` disables D3D12 rendering. Use
  `hidden=True` (`GT4_HIDDEN=1`) whenever a test needs PNG captures or `get_camera()` / GPU perf timings.
- **Fresh memcard stops on `EntryRoot`**: On a brand-new `GT4_MEMCARD` folder, GT4 prompts for a driver
  name on `EntryRoot` with focus initially on `key_enter`. Either pass `memcard_template=<existing_dir>` or
  handle `root_screen(ui) == "EntryRoot"` as in Recipe 1.
- **Course loaded as Tsukuba unexpectedly**: Check `st["course_code"]` — GT4 falls back to `tsukuba` on
  typos (e.g., use `"mini"` for Autumn Ring Mini).
