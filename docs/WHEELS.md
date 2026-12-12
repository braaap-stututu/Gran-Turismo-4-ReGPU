# Steering wheels and force feedback: how GT4 does it, and the port's plan

Status: implemented. The virtual DFP is `src/hal/iop_lgdev.cpp`, the PC wheel is `src/host/wheel.cpp`
(DirectInput 8), and the launcher's Wheel tab sets it up.

- Verified with a scripted wheel (`GT4_WHEEL_FAKE`): GT4 drives a race from it, and steering, accelerator
  and brake all go the right way.
- A Thrustmaster T300 RS was reported pulling the wrong way. `ffb_invert = true` (the launcher's "Invert force
  feedback" switch) turns GT4's road and tyre forces round for such a wheel; the springs and dampers centre on
  the wheel's position whichever way its driver takes the direction. Which way is right for most wheels is still
  unconfirmed.

## How GT4 talks to a wheel on the PS2

GT4 has no wheel code of its own. It links Logitech's PS2 SDK:

- On the IOP, it loads `usbd.irx` (Sony's USB stack) and then `lgdev.irx`. `lgdev.irx` is Logitech's
  driver, version string `liblgdev version 1.11.036, built on Jan 27 2005`.
- On the EE, the client side is `liblgdev`. It talks to the IOP through one SIF RPC server,
  **`0x046D046D`** (`0x046D` is Logitech's USB vendor ID).
- Every call passes the same 0x240-byte buffer both ways. The buffer is `D_00873F40`; the RPC client
  is `D_00873F00`.

The EE wrappers are in `third_party/gt4-decomp/src/libstream/unit_005547E8/func_00560AC0` through
`func_00561D10`. These are the RPC function numbers:

| fno | EE wrapper | Meaning (from the arguments) |
|---|---|---|
| 1 | `00560AC0(index, &info24)` | device info for USB slot `index` (0 or 1) |
| 2 | `00560B88(index, &handle)` | open |
| 3 | `00560C28(handle)` | close |
| 4 | `00560CA0(handle, prop, &value)` | get property. Prop `0x10005` returns the VID:PID; `0x046DC298` is a Driving Force Pro |
| 5 | `00560D50(handle, prop, value)` | set property. GT4 sets prop 4 = 1 on a DFP (900° mode) and prop 2 = 0 (probably the wheel's own centring spring off) |
| 6 | `00560DE8(handle, fmt, &pos24)` | read position, sync (and `00561820` async) |
| 7 | `00561040(handle, &forceId, &effect60)` | download (create) a force effect |
| 8 | `00561288(forceId)` | play an effect |
| 9 | `005613E0(forceId)` | stop an effect |
| 0xA | `00561538(forceId)` | destroy an effect |
| 0xD | `00561170(forceId, &effect60)` | update an effect's parameters |
| 0xE | `00560EC0(n, ...)` | read up to 4 devices at once (not called by GT4) |
| 0xF / 0x10 | `00561300` / `00561458(n, ids)` | play or stop up to 16 effects |
| 0xC | | version. The port already answers `0x010B2400` |
| 0x11 | `005615B0` | a 0x160-byte status snapshot |

The game's wheel layer is the rest of `unit_005547E8`, `func_00555050` to `func_005563F0`. It works
like this:

1. **Open.** `func_00555760` closes any open wheels, then walks USB slots 0 and 1 with fn 1, 2, 4
   and 5. For each wheel it creates three looping force effects (duration -1). Each effect is a
   0x3C-byte descriptor whose first word is the effect type:
   The descriptor is `{type, duration, delay, p0..p5, ...}`. These are the three effects:
   - **type 0, constant force**: p0 is the magnitude, -255..255; p1 is 90, a direction. During a race
     GT4 streams p0 between about -200 and +220. When the wheel is turned left the force is negative,
     which centres it, so positive pushes the wheel left (the DFP's convention).
   - **type 0x10, damper**: p2 and p3 are the coefficients, p4 and p5 the saturations, all 0..255. In a
     race GT4 sends 32, 32, 128, 255.
   - **type 7, centring spring**: p0 is the offset (±0x7FFF), p1 the deadband (0..0x10000), p2 and p3
     the coefficients, p4 and p5 the saturations. It is on at 128 in the menus and zeroed in races,
     where the constant force does the centring.
2. **Read.** Every frame, `func_00555678` reads the 24-byte position record with fn 6. `lgdev.irx`
   (disassembled from the disc) keeps the latest six records, already converted from the wheel's
   USB report:
   - `+0`: u16 type. 0 is a fresh sample, 1 repeats the last one, 0xFF means no device.
   - `+2`: eight 16-bit axes. The signed ones run -32767..32767, auto-calibrated; the pedals run
     0..65535.
   - `+0x12`: the hat.
   - `+0x14`: the 32 buttons.

   GT4 uses axis 0 (the wheel, negative is left), axis 1, axes 6 and 7 (accelerator and brake,
   0 is released), the hat and the buttons.
3. **Force updates.** The race code calls `func_00555AA0`, `00555C90`, `00555E18` and `00555F68`
   with enable flags, a strength and the spring or damper coefficients. Those calls queue
   commands; a wheel thread applies them with fn 0xD (update) and fn 8 (play).

Above that, the menus use the `GranTurismo4::OptionRaceInputGTForce` and `OptionRaceInputPortPS2`
classes. GT4 treats the wheel as a separate device beside the DualShock 2. A DFP (PID `C298`) gets
900° mode; any other Logitech PID is driven as a GT Force at about 200°.

### Before this work

The old stub in `src/hal/iop_cdvd.cpp` answered 0 (success) to every call. GT4 took that to mean a
wheel was plugged in, one that read all zeros and whose forces were thrown away. Now a missing wheel
fails fn 1 and fn 2, as an empty USB port does.

## Plan for modern wheels: Logitech, Thrustmaster, Fanatec, Simagic, Moza and others

Hook one level above the PS2 hardware: present GT4 with a **virtual Driving Force Pro** through
the `0x046D046D` server that is already in place, and drive it from any real PC wheel.

PCSX2 has to emulate the USB device itself: HID reports plus Logitech's "classic" force commands
(its usb-pad wheel code). The port instead swaps out `lgdev.irx` entirely, so it handles
liblgdev's calls one level up. That level is simpler: whole effects with their parameters, rather
than raw HID packets.

### Input

- Use **DirectInput 8** for both input and force feedback (`dinput8`, part of Windows).
  - Every brand's PC driver exposes its wheel this way: Logitech G-series, Thrustmaster T-series,
    Fanatec, Simagic, Moza, Simucube, Cammus and so on.
  - They all expose DirectInput force feedback through the HID PID standard: constant force,
    spring, damper and periodic effects.
  - Wine and Proton support it too.
  - SDL3's haptic API is a thin layer over DirectInput on Windows and covers fewer effect types,
    so it adds nothing.
- A new host module, `src/host/wheel.cpp`:
  - Enumerates game controllers that have force feedback (`DIDC_FORCEFEEDBACK`) and opens the
    chosen one with background, non-exclusive access. Force feedback needs exclusive access, taken
    while the window has focus.
  - Polls it at 250 Hz or more on its own thread.
  - Maps axes and buttons from the user's set-up:
    - steering;
    - throttle, brake and clutch, as separate or combined axes, each invertible;
    - deadzones and a curve;
    - wheel buttons to DS2 buttons (shift up and down, look back, and so on);
    - an H-shifter.
- **Steering range:** GT4 assumes a DFP turns 900°. Setting the actual lock is brand-specific
  (Logitech G Hub, Fanatec and Thrustmaster each have their own way), so the default is to scale
  in software. The `wheel_range` setting is the degrees the game's full lock maps onto. Tell users
  to set their driver to 900° or more.

### The virtual DFP (inside `LgDev()`)

- fn 1 and 2 report one device, but only when a wheel is configured and present. fn 4
  `0x10005` returns `0x046DC298`, so GT4 uses its DFP path and 900° mode.
- fn 6 fills the 24-byte position from `wheel.cpp`'s latest sample, in the exact layout
  `lgdev.irx` uses. Step 1 below pins that layout down.
- fn 7, D, 8, 9, A, F and 0x10 keep a table of up to 16 effects. Each Logitech effect becomes a
  DirectInput effect:

  | GT4 / liblgdev | DirectInput | Notes |
  |---|---|---|
  | type 0 (constant) | `GUID_ConstantForce` | magnitude scaled to ±10000 times the overall gain |
  | type 7 (spring) | `GUID_Spring` | offset, positive and negative coefficients, deadband |
  | type 0x10 (damper) | `GUID_Damper` | coefficients |
  | periodic types, if any are seen | `GUID_Sine`, etc. | kerbs and rumble strips |

  Updates (fn 0xD) call `IDirectInputEffect::SetParameters` with
  `DIEP_TYPESPECIFICPARAMS | DIEP_NODOWNLOAD`, then download in a batch on the wheel thread. That
  keeps the game thread free of driver latency.

### Settings

`gt4.ini`, plus a new Wheel page in the launcher's Controls tab:

- `wheel = auto | off | <device GUID or name>`
- `wheel_range = 900`
- `ffb_gain`, plus separate `ffb_spring`, `ffb_damper` and `ffb_constant` gains
- `wheel_deadzone`
- the pedal axes, with `pedals_combined` and per-axis invert
- `wheel_buttons` mapping

The launcher's Wheel tab has three panels:
- **Steering wheel:** the wheel picker, rotation and deadzone sliders, and the four force strengths.
- **Inputs:** live axes, buttons and hats of any connected device. They come from `gt4pc --wheel-watch`,
  which the launcher runs while the tab is shown (`WheelWatch` in `WheelBindings.cs`) and stops when
  the game starts. It writes JSON lines to stdout: `{"devices":[{id,name,vid,pid,wheel,forceFeedback,
  axes:[present axis indices],buttons,hats}]}` every 2 s, and `{"state":{"<id>":{"a":[8 axes],
  "r":[where each rests], "b":"0101…","h":[POV in hundredths of a degree, or -1]}}}` about 30 times a second. It reads with
  the game's own DirectInput code, so device ids match the bindings. It exits when stdout closes.
- **Controls:** the bindings (`wwwroot/wheelmap.js`, as the PGR4 and FM2 launchers' Controls tab).
  Each control has **Bind** (replace), **+ Add** (another input; any of them works) and **Default**.
  Bind listens for 10 s (Esc cancels) for the axis that moved most from where it started (more than
  6500), a newly pressed button or hat direction, a key, or a mouse button. Steering takes only an
  axis: turn the wheel right, and it is stored reversed if that read as negative. Steering chips have
  an invert toggle; pedals and levers need none (they are read from rest, either way). A key does
  one thing: binding it removes it from other controls.

**Where a pedal rests** (`SettleRest` in `wheel.cpp`, for the game and the launcher): DirectInput reads every
axis as its centre until the wheel first reports, and a wheel reports only when something on it moves. Two
reports of a Logitech G920 with both pedals floored for good came from taking that centre for the rest. An
axis's first value now stands only until it moves; a jump from the centre (or, in the first report, from one
end to the other) is the real rest. `GT4_WHEEL_FAKE_AXES="t:x,y,z,rx,ry,rz,s0,s1;..."` scripts such a wheel's
raw axes, in the game and in `--wheel-watch`.

`gt4pc --wheel-probe <file> [seconds]` (the device list as JSON, and the axis moved furthest) is
kept for scripts.

### Bindings (`wheel_bindings.ini`)

Separate pedals, shifters, handbrakes, button boxes and keyboard keys join the wheel through
`wheel_bindings.ini` beside `gt4pc.exe`. The launcher writes it; the game reads it when it opens the
wheel. Spec II reads the retail file: when its own folder has none and the parent folder has
`gt4pc.exe`, it uses the parent's. `GT4_WHEEL_BINDINGS` overrides the path for tests.

```
# device 046dc24f Logitech G29 Driving Force Racing Wheel
throttle=30b70001/a1
steer=046dc24f/a0-
brake=30b70001/a2
gear1=06a30d67/b0
handbrake=keyboard/k72
```

- A **device** is its USB vendor and product id in hex (`046dc24f`), with `#1`, `#2` … for the second
  and later of the same kind, or `keyboard`. The `# device` comment lines keep each device's name for
  the page while it is unplugged.
- A **source** is one of:
  - an axis `a0`..`a7` (X, Y, Z, X/Y/Z rotation, two sliders). A trailing `-` reverses a steering
    axis. Pedals and the handbrake are read as the distance from where they rest, so they need no
    reversing;
  - a button `b<n>` (0-based);
  - a hat direction `h<n>u|d|l|r`;
  - a key `k<virtual key>` (mouse buttons are virtual keys 1, 2, 4, 5 and 6). Keys count only while
    the game window has focus.
- Steering bound to an axis of the force-feedback wheel also moves the forces to that axis, reversed
  with it.
- **Targets:**
  - `steer` (axes, summed), `steerleft` and `steerright` (buttons or keys: full lock);
  - `throttle`, `brake` and `handbrake`;
  - `gear1`..`gear7` and `gearr` (the H-shifter);
  - the DFP's buttons: `cross`, `square`, `circle`, `triangle`, `start`, `select`, `l1`, `r1`, `l2`,
    `r2`, `l3`, `r3`, `shiftdown` and `shiftup` (the gear stick);
  - the d-pad: `up`, `down`, `left` and `right`.
- A target left out keeps its default: the gt4.ini axes for steering and pedals, and the wheel's own
  buttons and hat. Binding a wheel button elsewhere takes it off its default.
- Several devices are open at once. The force-feedback wheel is opened exclusive (for its effects);
  the rest are opened non-exclusive.

**The DFP's buttons as GT4 reads them.** In lgdev's record, `+0x12` is the hat (0..7 clockwise from
up, 8 centred) and `+0x14` is the buttons word. For a DFP, GT4 (`func_005665E8`) reads only bits
16..29:

| bit | 16 | 17 | 18 | 19 | 20 | 21 | 22 | 23 | 24 | 25 | 26 | 27 | 28 | 29 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| button | Cross | Square | Circle | Triangle | Start | Select | L1 (left paddle) | R1 (right paddle) | L2 | R2 | L3 | R3 | stick shift down | stick shift up |

Bits 30 and 31 come from the pedals. Before this work, DirectInput button n went to bit n, so most
buttons did nothing. With nothing bound, a wheel's buttons follow the Logitech G29 order:
0 Cross, 1 Square, 2 Circle, 3 Triangle, 4 R1, 5 L1, 6 R2, 7 L2, 8 Select, 9 Start, 10 R3, 11 L3,
and hat 0 is the d-pad.

**GT4's default DFP set-up:**
- L1 shift down, R1 shift up;
- Circle handbrake, Triangle reverse (held);
- Select change view, Start pause;
- L2 back view, R2 special, R3 best line (licences);
- d-pad left and right look left and right; up is the ghost, down the rear view.

The player can change this set-up in GT4's own options, so the port's handbrake and H-shifter don't
use buttons. Instead, the race input override (`func_0043CF90`, the DFP case, after `func_0043CA78`)
sets GT4's controller functions directly with `func_00438870(out, id, 1)`. The ids come from the name
table at `0x622E28`:

| id | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 |
|---|---|---|---|---|---|---|---|---|---|---|
| function | LSTEER | RSTEER | SHIFTDOWN | SHIFTUP | ACCEL | BRAKE | SIDEBRAKE | REVERSEGEAR | SPECIAL | PLAYVIEW |

| id | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 |
|---|---|---|---|---|---|---|---|---|
| function | BACKVIEW | FRONTVIEW | REARVIEW | LEFTVIEW | RIGHTVIEW | LICENCE_BEST_LINE | GHOST | PAUSE |

- **Handbrake:** SIDEBRAKE (6) while the bound axis is at least half pressed, or the key or button is
  held.
- **H-shifter:** GT4 has no "select gear n", so the port shifts toward the lever.
  - The race HUD's `setGear` (`RaceSimplePanel` and `RaceOnboardPanel` overrides) reports the gear
    shown through `gt4_wheel_gear_shown` (0 = R).
  - When the lever moves to a gear, `gt4_wheel_shift` presses SHIFTUP (3) or SHIFTDOWN (2), one press
    every 120 ms, until the shown gear matches. It gives up after 10 presses, and needs a gear shown
    within the last second.
  - Reverse holds REVERSEGEAR (7) while the lever is in R.
  - Neutral (no gear held) leaves the gear alone.
  - The car needs a manual transmission for gears 1..7. With an automatic, only R does anything.

### Testing

- `GT4_WHEEL_FAKE="t:steer,throttle,brake;..."` scripts a wheel; times are seconds from the first
  read, steer is -1..1 and the pedals 0..1. `GT4_WHEEL_TRACE=1` logs every effect update and every
  change of the input (buttons word, hat, gear, handbrake, axes).
- In fake mode the keyboard bindings still apply, and `GT4_INPUT`'s `#<key>` steps press them. That is
  how the H-shifter, handbrake and stick shifts are tested: a `wheel_bindings.ini` with
  `gear1=keyboard/k49`, `handbrake=keyboard/k72` and so on, with `GT4_WHEEL_BINDINGS` pointing at it.
- Use them with `GT4_DIRECT_RACE=tsukuba` and no `GT4_AUTODRIVE`. The car then drives from the
  script alone.

### Still open

- Testing on real wheels: whether the force sign, the strength and the brands' pedal axes are
  right.
- Hot plugging. GT4 looks for wheels once, at boot, so plug the wheel in before starting.
- Default button order for wheels other than Logitech's. The G29 order is the default; other brands
  may need a few bindings.
- H-shifter and separate pedals on real hardware. They are tested only with keyboard bindings and
  `GT4_WHEEL_FAKE`.

### Risks

- Some wheels need their vendor app running for force feedback, notably Fanatec and Simagic. That
  needs a line in the README.
- Direct-drive bases are very strong. Start `ffb_gain` low (about 50%) and clamp the spring
  coefficient.
- GT4's force model was tuned for the DFP's weak motor. Expect to scale it per wheel; that is why
  the per-effect gains exist.
