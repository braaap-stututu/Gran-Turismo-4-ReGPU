#!/usr/bin/env python3
"""Autonomous testing SDK and CLI for GT4 ReGPU (retail gt4pc.exe).

Provides:
  - GT4Instance: spawns isolated, hidden/headless gt4pc.exe instances on Linux (Proton/Wine) or Windows
    with isolated memcard, logs, shader cache, and ephemeral GT4_CONTROL_PORT.
  - GT4Client: synchronous newline-delimited JSON TCP client for autonomous menu navigation, direct
    race launching, live car control, custom spline following, car teleportation, track spline
    sampling, deterministic frame stepping, DynamicsConductor snapshots, free camera, screenshots,
    and guest memory access.
"""
from __future__ import annotations

import argparse
import base64
import json
import math
import os
import platform
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any, Callable, Dict, Iterable, List, Optional, Sequence, Tuple, Union

ROOT = Path(__file__).resolve().parents[1]


class GT4AutoError(RuntimeError):
    """Raised when the GT4 automation server returns an error or times out."""


def to_wine_path(path: Union[str, Path]) -> str:
    p = str(Path(path).resolve())
    if platform.system() == "Windows":
        return p
    return "Z:" + p.replace("/", "\\")


def find_proton() -> Optional[Path]:
    """Locate Proton using the same search order as linux/play.sh."""
    env = os.environ.get("PROTON")
    if env and os.access(env, os.X_OK):
        return Path(env)
    home = Path.home()
    steams = [
        home / ".local/share/Steam",
        home / ".steam/steam",
        home / ".steam/root",
        home / ".var/app/com.valvesoftware.Steam/data/Steam",
    ]
    libs: List[Path] = []
    for s in steams:
        if s.is_dir():
            libs.append(s)
        vdf = s / "steamapps/libraryfolders.vdf"
        if vdf.is_file():
            for m in re.finditer(r'"path"\s+"([^"]+)"', vdf.read_text(errors="ignore")):
                p = Path(m.group(1))
                if p.is_dir():
                    libs.append(p)
    for name in ("Proton - Experimental", "Proton 11.0", "Proton 10.0", "Proton 9.0"):
        for lib in libs:
            cand = lib / "steamapps/common" / name / "proton"
            if cand.is_file() and os.access(cand, os.X_OK):
                return cand
    for s in steams:
        ct = s / "compatibilitytools.d"
        if ct.is_dir():
            for d in sorted(ct.glob("GE-Proton*"), reverse=True):
                cand = d / "proton"
                if cand.is_file() and os.access(cand, os.X_OK):
                    return cand
    return None


def find_default_exe() -> Path:
    for cand in (
        ROOT / "build/linux/gt4pc.exe",
        ROOT.parent / "app/gt4pc.exe",
        ROOT / "build/Release/gt4pc.exe",
        ROOT / "build/linux-game/gt4pc.exe",
    ):
        if cand.is_file():
            return cand
    raise FileNotFoundError("gt4pc.exe not found (build it first with linux/build.sh or cmake)")


def find_default_disc() -> Path:
    env = os.environ.get("GT4_DISC")
    if env and Path(env).is_file():
        return Path(env)
    for ini in (ROOT.parent / "app/gt4.ini", ROOT / "build/linux-game/gt4.ini"):
        if ini.is_file():
            for line in ini.read_text(errors="ignore").splitlines():
                m = re.match(r"^\s*disc\s*=\s*(.+?)\s*(?:#.*)?$", line)
                if m:
                    d = m.group(1).strip()
                    if re.match(r"^[Zz]:", d):
                        d = d[2:].replace("\\", "/")
                    if Path(d).is_file():
                        return Path(d)
    for cand in (
        ROOT.parent / "game/Gran Turismo 4.iso",
        ROOT / "SCUS-97328 (1.01).iso",
    ):
        if cand.is_file():
            return cand
    raise FileNotFoundError("Retail GT4 ISO not found (set GT4_DISC=/path/to/GT4.iso)")


def find_d3dcompiler_x64() -> Optional[Path]:
    for cand in (
        ROOT / "tools/d3dcompiler/x64/d3dcompiler_47.dll",
        ROOT.parent / "app/d3dcompiler_47.dll",
        ROOT.parent / "toolchain/d3dcompiler/x64/d3dcompiler_47.dll",
    ):
        if cand.is_file():
            return cand
    return None


class GT4Client:
    """Synchronous JSON-lines TCP client for a running GT4 ReGPU instance."""

    def __init__(self, host: str = "127.0.0.1", port: int = 0, timeout: float = 15.0):
        self.host = host
        self.port = int(port)
        self.timeout = timeout
        self._sock: Optional[socket.socket] = None
        self._buf = bytearray()
        self._next_id = 1

    def connect(self, timeout: Optional[float] = None) -> "GT4Client":
        self.close()
        t = self.timeout if timeout is None else timeout
        s = socket.create_connection((self.host, self.port), timeout=t)
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        s.settimeout(t)
        self._sock = s
        self._buf.clear()
        return self

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None

    def __enter__(self) -> "GT4Client":
        if self._sock is None:
            self.connect()
        return self

    def __exit__(self, *_exc: Any) -> None:
        self.close()

    def call(self, cmd: str, timeout: Optional[float] = None, **params: Any) -> Dict[str, Any]:
        if self._sock is None:
            self.connect()
        assert self._sock is not None
        req_id = self._next_id
        self._next_id += 1
        payload: Dict[str, Any] = {"id": req_id, "cmd": cmd}
        for k, v in params.items():
            if v is not None:
                payload[k] = v
        wire = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
        old_t = self._sock.gettimeout()
        if timeout is not None:
            self._sock.settimeout(timeout)
        try:
            self._sock.sendall(wire)
            while True:
                nl = self._buf.find(b"\n")
                if nl >= 0:
                    line = bytes(self._buf[:nl]).decode("utf-8", errors="replace")
                    del self._buf[: nl + 1]
                    resp = json.loads(line)
                    if not resp.get("ok", False):
                        raise GT4AutoError(resp.get("error", f"command {cmd!r} failed"))
                    return resp
                chunk = self._sock.recv(65536)
                if not chunk:
                    raise GT4AutoError(f"connection closed while waiting for {cmd!r}")
                self._buf.extend(chunk)
        finally:
            if self._sock is not None and timeout is not None:
                try:
                    self._sock.settimeout(old_t)
                except OSError:
                    pass

    # --- Lifecycle & status ---
    def ping(self) -> bool:
        return bool(self.call("ping").get("pong"))

    def status(self) -> Dict[str, Any]:
        return self.call("status")

    def set_speed(self, speed: float) -> Dict[str, Any]:
        return self.call("set_speed", speed=float(speed))

    def get_logs(
        self,
        lines: int = 100,
        since: Optional[int] = None,
        filter: Optional[str] = None,
    ) -> List[str]:
        res = self.get_logs_since(lines=lines, since=since or 0, filter=filter)
        return list(res.get("lines", []))

    def get_logs_since(
        self,
        since: int = 0,
        lines: int = 200,
        filter: Optional[str] = None,
    ) -> Dict[str, Any]:
        return self.call("get_logs", lines=int(lines), since=int(since), filter=filter)

    def get_events(self, since: int = 0) -> Dict[str, Any]:
        return self.call("get_events", since=int(since))

    def get_perf_stats(self) -> Dict[str, Any]:
        return self.call("get_perf_stats")

    def get_camera(self) -> Dict[str, Any]:
        return self.call("get_camera")

    def get_threads(self) -> Dict[str, Any]:
        return self.call("get_threads")

    def get_input_state(self) -> Dict[str, Any]:
        return self.call("get_input_state")

    def start_recording(
        self,
        path: Optional[Union[str, Path]] = None,
        every_n: int = 1,
        max_frames: int = 0,
        ring_capacity: int = 600,
        clear_ring: bool = False,
    ) -> Dict[str, Any]:
        wire_path = to_wine_path(Path(path)) if path is not None else None
        return self.call(
            "start_recording",
            path=wire_path,
            every_n=int(every_n),
            max_frames=int(max_frames),
            ring_capacity=int(ring_capacity),
            clear_ring=bool(clear_ring),
        )

    def stop_recording(self) -> Dict[str, Any]:
        return self.call("stop_recording")

    def get_history(
        self,
        last_n: int = 120,
        since_step: int = 0,
        compact: bool = True,
    ) -> Dict[str, Any]:
        return self.call(
            "get_history",
            last_n=int(last_n),
            since_step=int(since_step),
            compact=bool(compact),
        )

    def quit(self) -> None:
        try:
            self.call("quit", timeout=2.0)
        except (OSError, GT4AutoError):
            pass
        self.close()

    def wait_until(
        self,
        predicate: Callable[[], Any],
        timeout: float = 60.0,
        poll: float = 0.1,
        desc: str = "condition",
    ) -> Any:
        deadline = time.monotonic() + timeout
        last_err: Optional[Exception] = None
        while time.monotonic() < deadline:
            try:
                val = predicate()
                if val:
                    return val
            except Exception as exc:
                last_err = exc
            time.sleep(poll)
        extra = f" (last error: {last_err})" if last_err else ""
        raise GT4AutoError(f"timed out after {timeout:.1f}s waiting for {desc}{extra}")

    def wait_for_race(self, timeout: float = 60.0, min_cars: int = 1) -> Dict[str, Any]:
        def _ready() -> Optional[Dict[str, Any]]:
            st = self.get_race_state()
            if st.get("in_race") and st.get("car_count", 0) >= min_cars and st.get("race_step", 0) > 0:
                return st
            return None

        return self.wait_until(_ready, timeout=timeout, poll=0.15, desc="race to start")

    def wait_for_ui(self, timeout: float = 45.0, min_widgets: int = 1) -> Dict[str, Any]:
        def _ready() -> Optional[Dict[str, Any]]:
            ui = self.get_ui_state()
            if ui.get("ui_active") and len(ui.get("widgets", [])) >= min_widgets:
                return ui
            return None

        return self.wait_until(_ready, timeout=timeout, poll=0.15, desc="UI to appear")

    # --- Menu navigation & live input ---
    def get_ui_state(self) -> Dict[str, Any]:
        return self.call("get_ui_state")

    @staticmethod
    def focused_widget(ui_state: Dict[str, Any]) -> Optional[Dict[str, Any]]:
        """Return the currently focused widget dict from a get_ui_state() snapshot, if any."""
        faddr = ui_state.get("focused_widget", 0)
        for w in ui_state.get("widgets", []):
            if w.get("focused") or (faddr and w.get("addr") == faddr):
                return w
        return None

    @staticmethod
    def root_screen(ui_state: Dict[str, Any]) -> Optional[str]:
        """Return the top-level visible GT4 screen name (e.g. 'TopRoot', 'ArcadeRoot', 'EntryRoot')."""
        for w in ui_state.get("widgets", []):
            if w.get("visible") and w.get("text"):
                return str(w["text"])
        return None

    def find_widgets(
        self,
        name: Optional[str] = None,
        visible: Optional[bool] = True,
        enabled: Optional[bool] = None,
        ui_state: Optional[Dict[str, Any]] = None,
    ) -> List[Dict[str, Any]]:
        ui = ui_state if ui_state is not None else self.get_ui_state()
        out = []
        for w in ui.get("widgets", []):
            if visible is not None and bool(w.get("visible")) != visible:
                continue
            if enabled is not None and bool(w.get("enabled")) != enabled:
                continue
            if name is not None:
                text = w.get("text", "")
                if name.lower() not in text.lower():
                    continue
            out.append(w)
        return out

    def tap(
        self,
        buttons: Union[str, Sequence[str]],
        duration: float = 0.18,
        wait: bool = True,
    ) -> Dict[str, Any]:
        if isinstance(buttons, str):
            return self.call("tap", button=buttons, duration=duration, wait=wait)
        return self.call("tap", buttons=list(buttons), duration=duration, wait=wait)

    def set_input(
        self,
        buttons: Optional[Sequence[str]] = None,
        mask: int = 0,
        lx: Optional[float] = None,
        ly: Optional[float] = None,
        rx: Optional[float] = None,
        ry: Optional[float] = None,
        l2: float = 0.0,
        r2: float = 0.0,
        duration: Optional[float] = None,
        frames: Optional[int] = None,
        replace: bool = False,
        clear: bool = False,
    ) -> Dict[str, Any]:
        return self.call(
            "set_input",
            buttons=list(buttons) if buttons else None,
            mask=mask,
            lx=lx,
            ly=ly,
            rx=rx,
            ry=ry,
            l2=l2,
            r2=r2,
            duration=duration,
            frames=frames,
            replace=replace,
            clear=clear,
        )

    def set_mouse(
        self,
        u: Optional[float] = None,
        v: Optional[float] = None,
        left: Optional[bool] = None,
        right: Optional[bool] = None,
        middle: Optional[bool] = None,
        click: Optional[str] = None,
        duration: float = 0.12,
        active: bool = True,
    ) -> Dict[str, Any]:
        return self.call(
            "set_mouse",
            u=u,
            v=v,
            left=left,
            right=right,
            middle=middle,
            click=click,
            duration=duration,
            active=active,
        )

    def focus_widget(self, addr: int) -> Dict[str, Any]:
        return self.call("focus_widget", addr=int(addr))

    def click_widget(self, addr: int, duration: float = 0.14) -> Dict[str, Any]:
        return self.call("click_widget", addr=int(addr), duration=duration)

    def type_text(self, text: str) -> Dict[str, Any]:
        return self.call("type_text", text=text)

    def clear_inputs(self) -> Dict[str, Any]:
        return self.call("clear_inputs")

    # --- Direct race & hot switching ---
    def launch_race(
        self,
        course: str = "nurburgring",
        car: str = "ka_01",
        opponents: Optional[Sequence[str]] = None,
        grid_cars: int = 0,
        race: str = "sample_entry_6",
        mode: str = "single_race",
        camera: int = 2,
        laps: int = 0,
        start_type: Optional[Union[str, int]] = None,
        skip_countdown: bool = False,
        exit_current: bool = True,
        wait: bool = False,
        timeout: float = 60.0,
    ) -> Dict[str, Any]:
        prev_gen = 0
        if wait:
            try:
                prev_gen = int(self.get_race_state().get("race_generation", 0))
            except GT4AutoError:
                prev_gen = 0
        res = self.call(
            "launch_race",
            course=course,
            car=car,
            opponents=list(opponents) if opponents else None,
            grid_cars=grid_cars,
            race=race,
            mode=mode,
            camera=camera,
            laps=laps,
            start_type=start_type,
            skip_countdown=skip_countdown,
            exit_current=exit_current,
        )
        if wait:
            def _loaded() -> Optional[Dict[str, Any]]:
                st = self.get_race_state()
                if st.get("in_race") and st.get("car_count", 0) >= 1:
                    if int(st.get("race_generation", 0)) > prev_gen:
                        return st
                return None
            return self.wait_until(_loaded, timeout=timeout, poll=0.15, desc=f"race {course!r} to load")
        return res

    def skip_countdown(self, timeout_ms: int = 5000) -> Dict[str, Any]:
        return self.call("skip_countdown", timeout_ms=int(timeout_ms))

    # --- Car control & AI ---
    def set_wheel(
        self,
        steer: float = 0.0,
        throttle: float = 0.0,
        brake: float = 0.0,
        handbrake: float = 0.0,
        gear: int = -1,
        buttons: int = 0,
        hat: int = 0xFF,
        active: bool = True,
    ) -> Dict[str, Any]:
        return self.call(
            "set_wheel",
            active=active,
            steer=float(steer),
            throttle=float(throttle),
            brake=float(brake),
            handbrake=float(handbrake),
            gear=int(gear),
            buttons=int(buttons),
            hat=int(hat),
        )

    def set_car_control(
        self,
        car: int = 0,
        steer: float = 0.0,
        throttle: float = 0.0,
        brake: float = 0.0,
        handbrake: float = 0.0,
        boost: bool = False,
        gear: Optional[int] = None,
        active: bool = True,
        clear_spline: bool = True,
    ) -> Dict[str, Any]:
        return self.call(
            "set_car_control",
            car=int(car),
            active=active,
            steer=float(steer),
            throttle=float(throttle),
            brake=float(brake),
            handbrake=float(handbrake),
            boost=bool(boost),
            gear=gear,
            clear_spline=clear_spline,
        )

    def set_car_ai(
        self,
        car: int = 0,
        mode: Optional[Union[str, int]] = None,
        lane: Optional[int] = None,
        bspec_cmd: Optional[int] = None,
        bspec_arg: int = 0,
    ) -> Dict[str, Any]:
        return self.call(
            "set_car_ai",
            car=int(car),
            mode=mode,
            lane=lane,
            bspec_cmd=bspec_cmd,
            bspec_arg=int(bspec_arg),
        )

    # --- Splines & course geometry ---
    def sample_course_spline(self, lane: int = -1, step_m: float = 10.0) -> Dict[str, Any]:
        return self.call("sample_course_spline", lane=int(lane), step_m=float(step_m))

    def set_spline(
        self,
        points: Sequence[Union[Dict[str, Any], Sequence[float]]],
        car: int = 0,
        loop: bool = True,
        max_speed: float = 40.0,
        **cfg: Any,
    ) -> Dict[str, Any]:
        return self.call(
            "set_spline",
            car=int(car),
            points=list(points),
            loop=bool(loop),
            max_speed=float(max_speed),
            **cfg,
        )

    def clear_spline(self, car: int = -1) -> Dict[str, Any]:
        return self.call("clear_spline", car=int(car))

    @staticmethod
    def offset_spline(
        points: Sequence[Dict[str, Any]],
        lateral_offset_m: float = 0.0,
        speed: Optional[float] = None,
    ) -> List[Dict[str, Any]]:
        """Build a custom spline offset laterally (+ = right of travel) from sampled course points."""
        out: List[Dict[str, Any]] = []
        n = len(points)
        for i, p in enumerate(points):
            x, y, z = float(p["x"]), float(p.get("y", 0.0)), float(p["z"])
            if lateral_offset_m != 0.0 and n >= 2:
                nxt = points[(i + 1) % n]
                prv = points[(i - 1) % n]
                fx, fz = float(nxt["x"]) - float(prv["x"]), float(nxt["z"]) - float(prv["z"])
                ln = math.hypot(fx, fz)
                if ln > 1e-5:
                    # Right-handed Y-up: right of forward (fx, fz) is (-fz, fx)
                    rx, rz = -fz / ln, fx / ln
                    x += rx * lateral_offset_m
                    z += rz * lateral_offset_m
            wp: Dict[str, Any] = {"x": x, "y": y, "z": z}
            if speed is not None:
                wp["speed"] = float(speed)
            out.append(wp)
        return out

    # --- Moving cars around the track ---
    def teleport_car(
        self,
        car: int = 0,
        x: Optional[float] = None,
        y: Optional[float] = None,
        z: Optional[float] = None,
        heading: float = 0.0,
        distance: Optional[float] = None,
        lane: int = -1,
        lateral_offset: float = 0.0,
        speed: Optional[float] = None,
        lap: Optional[int] = None,
        sync_sector: bool = True,
        skip_countdown: bool = True,
    ) -> Dict[str, Any]:
        if distance is not None:
            return self.call(
                "teleport_car",
                car=int(car),
                distance=float(distance),
                lane=int(lane),
                lateral_offset=float(lateral_offset),
                speed=speed,
                lap=lap,
                sync_sector=sync_sector,
                skip_countdown=skip_countdown,
            )
        if x is None or z is None:
            raise ValueError("teleport_car requires either distance=... or x=..., z=...")
        return self.call(
            "teleport_car",
            car=int(car),
            x=float(x),
            y=float(y or 0.0),
            z=float(z),
            heading=float(heading),
            speed=speed,
            lap=lap,
            sync_sector=sync_sector,
            skip_countdown=skip_countdown,
        )

    # --- Race state, stepping, snapshots, camera, screenshots, memory ---
    def get_race_state(self) -> Dict[str, Any]:
        return self.call("get_race_state")

    def get_car(self, car: int = 0) -> Dict[str, Any]:
        st = self.get_race_state()
        cars = st.get("cars", [])
        if car < 0 or car >= len(cars):
            raise GT4AutoError(f"car {car} not in race ({len(cars)} cars)")
        return cars[car]

    def pause(self) -> Dict[str, Any]:
        return self.call("pause")

    def resume(self) -> Dict[str, Any]:
        return self.call("resume")

    def step(self, frames: int = 1, include_state: bool = False, timeout: float = 20.0) -> Dict[str, Any]:
        return self.call("step", timeout=timeout, frames=int(frames), include_state=bool(include_state))

    def save_snapshot(self, slot: str = "default") -> Dict[str, Any]:
        return self.call("save_snapshot", slot=str(slot))

    def load_snapshot(self, slot: str = "default") -> Dict[str, Any]:
        return self.call("load_snapshot", slot=str(slot))

    def set_camera(
        self,
        eye: Sequence[float],
        target: Sequence[float],
        up: Sequence[float] = (0.0, 1.0, 0.0),
        fov: float = 0.0,
    ) -> Dict[str, Any]:
        return self.call(
            "set_camera",
            eye=[float(v) for v in eye],
            target=[float(v) for v in target],
            up=[float(v) for v in up],
            fov=float(fov),
        )

    def clear_camera(self) -> Dict[str, Any]:
        return self.call("clear_camera")

    def screenshot(
        self,
        path: Optional[Union[str, Path]] = None,
        source: str = "target",
        alpha: bool = False,
        timeout: float = 15.0,
    ) -> Tuple[bytes, int, int]:
        res = self.call("screenshot", timeout=timeout, source=source, alpha=alpha, include_data=True)
        png = base64.b64decode(res["png_base64"])
        if path is not None:
            Path(path).parent.mkdir(parents=True, exist_ok=True)
            Path(path).write_bytes(png)
        return png, int(res["width"]), int(res["height"])

    def read_mem(self, addr: int, size: int = 4) -> bytes:
        res = self.call("read_mem", addr=int(addr), size=int(size))
        return base64.b64decode(res["data_base64"])

    def write_mem(
        self,
        addr: int,
        data: Optional[bytes] = None,
        u32: Optional[int] = None,
        f32: Optional[float] = None,
    ) -> Dict[str, Any]:
        return self.call(
            "write_mem",
            addr=int(addr),
            data_base64=base64.b64encode(data).decode("ascii") if data is not None else None,
            u32=u32,
            f32=f32,
        )


class GT4Instance:
    """Manages an isolated gt4pc.exe process (Linux Proton/Wine or native Windows)."""

    def __init__(
        self,
        proc: subprocess.Popen,
        client: GT4Client,
        work_dir: Path,
        keep_dir: bool = False,
    ):
        self.proc = proc
        self.client = client
        self.work_dir = work_dir
        self.keep_dir = keep_dir

    @classmethod
    def launch(
        cls,
        exe: Optional[Union[str, Path]] = None,
        disc: Optional[Union[str, Path]] = None,
        direct_race: Optional[Union[str, Dict[str, Any], List[Dict[str, Any]]]] = None,
        hidden: bool = True,
        headless: bool = False,
        warp: bool = False,
        speed: Optional[float] = None,
        movie_cut: Optional[float] = 8.0,
        autodrive: bool = False,
        audio: bool = False,
        physics_hz: int = 60,
        render_scale: float = 1.0,
        width: int = 640,
        height: int = 480,
        clock_seed: Optional[int] = None,
        memcard_template: Optional[Union[str, Path]] = None,
        shader_cache_src: Optional[Union[str, Path]] = None,
        extra_env: Optional[Dict[str, str]] = None,
        keep_dir: bool = False,
        startup_timeout: float = 45.0,
        profile: Optional[str] = None,
    ) -> "GT4Instance":
        if profile not in (None, "original", "original_hd", "enhanced"):
            raise ValueError(f"unknown settings profile {profile!r}")
        exe_path = Path(exe).resolve() if exe else find_default_exe()
        disc_path = Path(disc).resolve() if disc else find_default_disc()
        work_dir = Path(tempfile.mkdtemp(prefix="gt4_auto_"))
        mc_dir = work_dir / "memcard"
        mc_dir.mkdir(parents=True, exist_ok=True)
        if memcard_template and Path(memcard_template).is_dir():
            shutil.copytree(memcard_template, mc_dir, dirs_exist_ok=True)

        # Build an isolated gt4.ini so user settings never interfere with automated runs.
        ini_path = work_dir / "gt4.ini"
        ini_lines = [
            "settings_version = 4" if profile else "settings_version = 3",
            f"width = {int(width)}",
            f"height = {int(height)}",
            "fullscreen = false",
            "vsync = false",
            "max_fps = 0",
            "discord_status = false",
            "telemetry = false",
            f"disc = {to_wine_path(disc_path)}",
        ]
        # To exercise a preset, let it choose physics and sampling as a fresh launch would.
        if profile:
            ini_lines.append(f"profile = {profile}")
        else:
            ini_lines.extend(["frame_interpolation = false", f"physics_hz = {int(physics_hz)}",
                              "aspect = 4:3", f"render_scale = {render_scale:g}", "clarity = false"])
        ini_path.write_text("\n".join(ini_lines) + "\n", encoding="utf-8")

        port_file = work_dir / "port.txt"
        env = os.environ.copy()
        env["GT4_CONTROL_PORT"] = "0"
        env["GT4_CONTROL_PORT_FILE"] = to_wine_path(port_file)
        env["GT4_INI"] = to_wine_path(ini_path)
        env["GT4_MEMCARD"] = to_wine_path(mc_dir)
        env["GT4_LOG_DIR"] = to_wine_path(work_dir)
        env["GT4_LOG_SYNC"] = "1"
        env["GT4_CROSS_DIM_FRAMES"] = "0"
        if hidden and not headless:
            env["GT4_HIDDEN"] = "1"
        if headless:
            env["GT4_HEADLESS"] = "1"
        if warp:
            env["GT4_WARP"] = "1"
        if speed is not None:
            env["GT4_SPEED"] = str(speed)
        if movie_cut is not None:
            env["GT4_MOVIE_CUT"] = str(movie_cut)
        if autodrive:
            env["GT4_AUTODRIVE"] = "1"
        if not audio:
            env["GT4_AUDIO"] = "0"
        if clock_seed is not None:
            env["GT4_CLOCK"] = str(int(clock_seed))

        # Isolate shader cache so concurrent instances never contend on a shared file.
        if shader_cache_src and Path(shader_cache_src).is_file():
            sc_copy = work_dir / "gt4_shaders64.cache"
            shutil.copy2(shader_cache_src, sc_copy)
            env["GT4_SHADER_CACHE_FILE"] = to_wine_path(sc_copy)
        else:
            default_sc = ROOT.parent / "app/gt4_shaders64.cache"
            if default_sc.is_file():
                sc_copy = work_dir / "gt4_shaders64.cache"
                shutil.copy2(default_sc, sc_copy)
                env["GT4_SHADER_CACHE_FILE"] = to_wine_path(sc_copy)
            else:
                env["GT4_SHADER_CACHE"] = "0"

        if direct_race is not None:
            if isinstance(direct_race, str):
                env["GT4_DIRECT_RACE"] = direct_race
            else:
                spec_path = work_dir / "direct_race.json"
                spec_path.write_text(json.dumps(direct_race), encoding="utf-8")
                env["GT4_DIRECT_RACE_SPEC"] = "@" + to_wine_path(spec_path)

        if extra_env:
            env.update(extra_env)

        # Prepare run directory with d3dcompiler_47.dll beside exe if needed on Linux.
        run_cwd = exe_path.parent
        stdout_log = (work_dir / "runner.log").open("wb")
        if platform.system() == "Windows":
            cmd = [str(exe_path), "--boot", str(disc_path)]
        else:
            # Ensure Microsoft's x64 d3dcompiler_47.dll is available beside exe or in run dir.
            d3d = find_d3dcompiler_x64()
            if d3d and not (run_cwd / "d3dcompiler_47.dll").is_file():
                # Copy into work_dir and symlink exe + fonts into work_dir so we don't mutate build/linux.
                run_cwd = work_dir / "bin"
                run_cwd.mkdir(parents=True, exist_ok=True)
                shutil.copy2(d3d, run_cwd / "d3dcompiler_47.dll")
                exe_link = run_cwd / exe_path.name
                os.symlink(exe_path, exe_link)
                if (exe_path.parent / "fonts").is_dir():
                    os.symlink(exe_path.parent / "fonts", run_cwd / "fonts")
                exe_path = exe_link

            prev_ov = env.get("WINEDLLOVERRIDES", "")
            env["WINEDLLOVERRIDES"] = "d3dcompiler_47=n" + (f";{prev_ov}" if prev_ov else "")
            env.setdefault("WINEDEBUG", "-all")
            env["VKD3D_SHADER_CACHE_PATH"] = str(work_dir / "vkd3d_cache")
            (work_dir / "vkd3d_cache").mkdir(parents=True, exist_ok=True)

            proton = find_proton()
            if proton is not None:
                compat = Path(env.get("GT4_COMPATDATA", str(Path.home() / ".gt4-linux/compatdata")))
                compat.mkdir(parents=True, exist_ok=True)
                env.setdefault("STEAM_COMPAT_CLIENT_INSTALL_PATH", str(Path.home() / ".steam/steam"))
                env["STEAM_COMPAT_DATA_PATH"] = str(compat)
                cmd = [str(proton), "run", str(exe_path), "--boot", to_wine_path(disc_path)]
            else:
                wine = env.get("GT4_WINE") or shutil.which("wine")
                if not wine:
                    stdout_log.close()
                    raise RuntimeError("No Proton or Wine found on Linux")
                cmd = [wine, str(exe_path), "--boot", to_wine_path(disc_path)]

        proc = subprocess.Popen(cmd, cwd=str(run_cwd), env=env, stdout=stdout_log, stderr=subprocess.STDOUT)
        stdout_log.close()

        # Wait for GT4_CONTROL_PORT_FILE and verify ping().
        deadline = time.monotonic() + startup_timeout
        port = 0
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                gt4_log = (work_dir / "gt4.log").read_text(errors="ignore") if (work_dir / "gt4.log").is_file() else ""
                run_log = (work_dir / "runner.log").read_text(errors="ignore") if (work_dir / "runner.log").is_file() else ""
                tail = "\n".join((gt4_log or run_log).splitlines()[-25:])
                raise GT4AutoError(f"gt4pc exited early (rc={proc.returncode}):\n{tail}")
            if port_file.is_file():
                txt = port_file.read_text(errors="ignore").strip()
                if txt.isdigit() and int(txt) > 0:
                    port = int(txt)
                    break
            time.sleep(0.05)

        if port <= 0:
            proc.terminate()
            raise GT4AutoError(f"timed out after {startup_timeout:.1f}s waiting for GT4_CONTROL_PORT_FILE ({work_dir})")

        client = GT4Client("127.0.0.1", port)
        while time.monotonic() < deadline:
            try:
                client.connect(timeout=5.0)
                if client.ping():
                    return cls(proc=proc, client=client, work_dir=work_dir, keep_dir=keep_dir)
            except (OSError, GT4AutoError):
                time.sleep(0.1)
        proc.terminate()
        raise GT4AutoError(f"timed out connecting to GT4 control server on 127.0.0.1:{port}")

    @property
    def log_path(self) -> Path:
        return self.work_dir / "gt4.log"

    def collect_diagnostics(self, log_tail: int = 80, include_history: int = 30) -> Dict[str, Any]:
        """Collect a rich diagnostic bundle (process exit, gt4.log tail, events, perf, threads, race, UI, camera)."""
        bundle: Dict[str, Any] = {
            "pid": self.proc.pid,
            "returncode": self.proc.poll(),
            "work_dir": str(self.work_dir),
            "log_path": str(self.log_path),
        }
        if self.log_path.is_file():
            try:
                lines = self.log_path.read_text(encoding="utf-8", errors="replace").splitlines()
                bundle["log_tail"] = lines[-log_tail:]
            except OSError as exc:
                bundle["log_error"] = str(exc)
        if self.proc.poll() is None:
            for name, fn in (
                ("status", self.client.status),
                ("perf", self.client.get_perf_stats),
                ("events", self.client.get_events),
                ("threads", self.client.get_threads),
                ("input", self.client.get_input_state),
                ("camera", self.client.get_camera),
                ("race_state", self.client.get_race_state),
                ("ui_state", self.client.get_ui_state),
                ("history", lambda: self.client.get_history(last_n=include_history, compact=True)),
            ):
                try:
                    bundle[name] = fn()
                except Exception as exc:
                    bundle[name] = {"error": str(exc)}
        return bundle

    def dump_diagnostics(self, out_path: Union[str, Path], **kwargs: Any) -> Path:
        p = Path(out_path)
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(self.collect_diagnostics(**kwargs), indent=2), encoding="utf-8")
        return p

    def close(self) -> None:
        try:
            self.client.quit()
        except Exception:
            pass
        if self.proc.poll() is None:
            try:
                self.proc.terminate()
                self.proc.wait(timeout=5)
            except Exception:
                try:
                    self.proc.kill()
                    self.proc.wait(timeout=3)
                except Exception:
                    pass
        if not self.keep_dir:
            shutil.rmtree(self.work_dir, ignore_errors=True)

    def __enter__(self) -> GT4Client:
        return self.client

    def __exit__(self, *_exc: Any) -> None:
        self.close()


def _cli() -> int:
    ap = argparse.ArgumentParser(description="CLI client for GT4 ReGPU automation control server")
    ap.add_argument("--port", type=int, required=True, help="TCP port of running gt4pc control server")
    ap.add_argument("--host", default="127.0.0.1")
    sub = ap.add_subparsers(dest="cmd", required=True)

    sub.add_parser("status")
    sub.add_parser("race-state")
    sub.add_parser("ui-state")
    sub.add_parser("perf")
    sub.add_parser("camera")
    sub.add_parser("events")
    sub.add_parser("threads")
    sub.add_parser("input-state")
    sub.add_parser("history")
    sub.add_parser("pause")
    sub.add_parser("resume")
    sub.add_parser("quit")

    p_step = sub.add_parser("step")
    p_step.add_argument("frames", type=int, nargs="?", default=1)
    p_step.add_argument("--state", action="store_true")

    p_tap = sub.add_parser("tap")
    p_tap.add_argument("button")
    p_tap.add_argument("--duration", type=float, default=0.18)

    p_shot = sub.add_parser("screenshot")
    p_shot.add_argument("out", help="Output PNG path")
    p_shot.add_argument("--source", choices=("target", "window"), default="target")

    p_tp = sub.add_parser("teleport")
    p_tp.add_argument("--car", type=int, default=0)
    p_tp.add_argument("--distance", type=float, default=None)
    p_tp.add_argument("--lane", type=int, default=-1)
    p_tp.add_argument("--lateral", type=float, default=0.0)
    p_tp.add_argument("--x", type=float, default=None)
    p_tp.add_argument("--y", type=float, default=0.0)
    p_tp.add_argument("--z", type=float, default=None)
    p_tp.add_argument("--heading", type=float, default=0.0)
    p_tp.add_argument("--speed", type=float, default=None)

    p_ctl = sub.add_parser("control")
    p_ctl.add_argument("--car", type=int, default=0)
    p_ctl.add_argument("--steer", type=float, default=0.0)
    p_ctl.add_argument("--throttle", type=float, default=0.0)
    p_ctl.add_argument("--brake", type=float, default=0.0)
    p_ctl.add_argument("--off", action="store_true")

    p_lr = sub.add_parser("launch-race")
    p_lr.add_argument("course")
    p_lr.add_argument("--car", default="ka_01")
    p_lr.add_argument("--mode", default="single_race")
    p_lr.add_argument("--grid", type=int, default=0)
    p_lr.add_argument("--opponents", nargs="*", default=None)

    p_logs = sub.add_parser("logs")
    p_logs.add_argument("--lines", type=int, default=50)

    args = ap.parse_args()
    with GT4Client(args.host, args.port) as c:
        if args.cmd == "status":
            print(json.dumps(c.status(), indent=2))
        elif args.cmd == "race-state":
            print(json.dumps(c.get_race_state(), indent=2))
        elif args.cmd == "ui-state":
            print(json.dumps(c.get_ui_state(), indent=2))
        elif args.cmd == "perf":
            print(json.dumps(c.get_perf_stats(), indent=2))
        elif args.cmd == "camera":
            print(json.dumps(c.get_camera(), indent=2))
        elif args.cmd == "events":
            print(json.dumps(c.get_events(), indent=2))
        elif args.cmd == "threads":
            print(json.dumps(c.get_threads(), indent=2))
        elif args.cmd == "input-state":
            print(json.dumps(c.get_input_state(), indent=2))
        elif args.cmd == "history":
            print(json.dumps(c.get_history(), indent=2))
        elif args.cmd == "pause":
            print(json.dumps(c.pause(), indent=2))
        elif args.cmd == "resume":
            print(json.dumps(c.resume(), indent=2))
        elif args.cmd == "quit":
            c.quit()
        elif args.cmd == "step":
            print(json.dumps(c.step(args.frames, include_state=args.state), indent=2))
        elif args.cmd == "tap":
            print(json.dumps(c.tap(args.button, duration=args.duration), indent=2))
        elif args.cmd == "screenshot":
            png, w, h = c.screenshot(args.out, source=args.source)
            print(f"wrote {args.out} ({w}x{h}, {len(png)} bytes)")
        elif args.cmd == "teleport":
            print(json.dumps(c.teleport_car(
                car=args.car, x=args.x, y=args.y, z=args.z, heading=args.heading,
                distance=args.distance, lane=args.lane, lateral_offset=args.lateral, speed=args.speed
            ), indent=2))
        elif args.cmd == "control":
            print(json.dumps(c.set_car_control(
                car=args.car, steer=args.steer, throttle=args.throttle, brake=args.brake, active=not args.off
            ), indent=2))
        elif args.cmd == "launch-race":
            print(json.dumps(c.launch_race(
                course=args.course, car=args.car, mode=args.mode, grid_cars=args.grid, opponents=args.opponents
            ), indent=2))
        elif args.cmd == "logs":
            for l in c.get_logs(args.lines):
                print(l)
    return 0


if __name__ == "__main__":
    sys.exit(_cli())
