# Gran Turismo 4 ReGPU

A native Windows port of **Gran Turismo 4** (NTSC-U, SCUS-97328 v1.01). It is not an emulator: the
game's own code is compiled to native x86 from the [gt4-decomp](https://github.com/gustavocanepa/gt4-decomp)
decompilation, and the PlayStation 2's hardware is replaced with native PC code, including a Direct3D 12
renderer modelled on [ReGPU](https://github.com/zer0ducksgiven/ReGPU). It also runs the fan mod
[Gran Turismo 4 Spec II](#gran-turismo-4-spec-ii).

**Latest release: [0.8.1 beta](https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/releases/tag/v0.8.1-beta)**
(18 December 2026). [Install it](#installing), or read the [known issues](#known-issues).

Created by [zeroducksgiven](https://github.com/zer0ducksgiven), developed with Claude Code.

> **No game data is included.** You need your own Gran Turismo 4 disc, as an `.iso` image (or a `.chd` made
> from it). The port reads
> everything (code tables, cars, tracks, sound, music) from it while it runs.
>
> An independent project, not affiliated with or endorsed by Sony Interactive Entertainment, Polyphony Digital
> or the gt4-decomp project.

## Screenshots

Captured from 0.5.2 on 13 Dec 2026 at render scale 4, with GT4's own 16:9 option on and the AI driving.

![Nürburgring Nordschleife](docs/screenshots/nurburgring.jpg)

| Circuit de la Sarthe | Grand Canyon (dirt) |
|---|---|
| ![Circuit de la Sarthe](docs/screenshots/sarthe.jpg) | ![Grand Canyon](docs/screenshots/grand-canyon.jpg) |

Extended Grid, 16 cars at Fuji Speedway:

![A 16-car race at Fuji Speedway](docs/screenshots/extended-grid.jpg)

Ultrawide (21:9) at Special Stage Route 5:

![Route 5 in 21:9](docs/screenshots/ultrawide.jpg)

## Status

A playable beta. The
[release notes](https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/releases) say what changed in each
version. Parts of the game that haven't been played through yet will have bugs: please send them from the
launcher's Report tab, or open an [issue](https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/issues).

What works:

- The intro and attract movies, with sound, and every top-level menu.
- GT Mode: the world map, events and championships, licences, dealers and buying cars, tune shops, GT Auto,
  the garage, car settings and the Driving Park.
- Arcade: single races and Time Trial on the circuit, city, and dirt and snow courses, through to the results
  and the replay.
- Replays: saving and loading, the Replay Theater, and replays saved on PCSX2.
- Photo mode.
- Sound: menu effects and music, engines, tyres and race music, with the PS2's reverb.
- Saves in the PS2's own memory card format.

## Game presets

Fresh installs use **Enhanced**. Choose **Original** or **Original HD** on the launcher's Graphics tab
for GT4's 4:3 framing, 60 Hz physics, original car detail, HUD, cameras and sound filter. Both leave
the right stick available for GT4's own controls. Changing individual choices shows **Custom**.

| Preset | Picture | Driving and sound |
|---|---|---|
| Original | 1× GS sampling for the 640×448 scene, 4:3 | GT4 timing, cameras and sound filter |
| Original HD | Window resolution, 4:3 | Same as Original |
| Enhanced | Window aspect, high car detail, Sharp UI, Clarity and texture packs | 360 Hz, extra camera and right-stick controls, trigger effects and clear sound |

Presets leave the disc, saves, bindings, wheel setup, display mode and race rules alone. Additional
lighting, paint, HDR and anti-aliasing are opt-in. The Original presets target the PS2 look. The
PC still presents a progressive image and small rasterization differences remain.

Existing installations keep their settings. For a minimal new `gt4.ini`, use `settings_version = 4`
and `profile = original_hd`, `original` or `enhanced`. Explicit keys take precedence regardless of
their order. Use the launcher to replace the preset's values together in a fully populated file.

## What the port adds

### Picture

- **Resolution:** any window or screen size, drawn at the screen's own resolution (native, the default) or from 1x to 6x the PS2's.
- **Ultrawide races:** on 21:9 and 32:9 screens, races fill the screen with a wider view. The HUD, mirror and
  race menus stay in the middle at 16:9. Menus and movies are 16:9 with bars.
- **Car detail:** GT4 swaps rival cars for simpler models from about 8 metres away. High keeps the detailed ones three
  times as far, Ultra ten times (it costs speed with a big grid). High by default; change it on the in-game ReGPU
  Graphics screen or in the launcher. Not in Spec II yet.
- **Texture packs made for PCSX2:** put a pack's folder (`SCUS-97328`, or its `replacements` folder) in a folder named
  `textures` beside `gt4pc.exe`. PNG, JPG and DDS pictures are read. **Texture packs** on the in-game ReGPU Graphics
  screen or in the launcher turns them off.
- **Mods:** replace GT4's own files (cars, courses, sounds, menus) without touching your disc image. Install them in
  the launcher's Mods tab from a zip, a folder or loose files, and switch them on and off there.
  [docs/MODS.md](docs/MODS.md) covers installing them, making one and packing it for others,
  and the commands scripts and AI agents can use. Not in Spec II.
- **Sharp UI:** the race HUD and the menus' lettering redrawn by hand to match GT4's, so they're sharp at any
  resolution. It's a remake, not an upscale. On by default; the launcher's Enhancements tab turns it off.
- **Clarity mode** (full-resolution effects, filtered scaling) and an optional deflicker filter.
- Shaders are compiled once and cached, so races don't hitch on new effects.
- **New renderer** (0.8.0, by [braaap-stututu](https://github.com/braaap-stututu)): cars and tracks are drawn on the
  graphics card instead of being worked out on the processor first. **Older renderer** on the launcher's Graphics tab
  draws races the way 0.7.3 did.
- **Optional effects,** all off by default, on the launcher's Graphics tab: screen-space lighting (contact shadows),
  ray-traced car shadows (needs a DirectX Raytracing card), clear-coat paint, GT7 tone mapping, and HDR output with a
  highlight roll-off and paper-white setting. In the game, F6 sharpens textures and F5 trades smoother 3D edges for
  speed; `msaa` in `gt4.ini` (2, 4 or 8) smooths the race scene's edges.
- **Widescreen by default:** GT4's own 16:9 option follows the shape of your window, so new games and old saves are
  16:9 without visiting GT4's Options. Pick 4:3 under Aspect ratio to play it the PS2's way.
- **Triple screens and VR** (experimental, not yet tried on real hardware): three screens each drawn from its own
  angle (launcher's Triple tab, F7 adjusts), and OpenXR headsets as a virtual screen or head-tracked stereo races
  (VR tab, F8 recentres).

### Sound

- **Clear sound:** effects and engines keep more of their high notes than on a PS2. On by default; Sound filter on
  the in-game Enhancements screen, or Clear sound in the launcher, switches to the PS2's own softer filter.

### Driving

- **360 Hz car physics** by default; the launcher can set it back to the PS2's 60 Hz. Replays play at the rate
  they were recorded at. See [docs/PHYSICS-360HZ.md](docs/PHYSICS-360HZ.md).
- **Extended Grid:** 6 (GT4's own) to 64 cars in Arcade races, GT Mode events and championships. The difficulty
  isn't rebalanced: you still start last, so every extra car is one more to pass. A GT Mode event with fewer
  rivals on its list than the grid needs uses some of them twice. Every car adds work for the CPU: past about
  48 cars even a fast PC can't always keep the race at full speed.
- **Career lap multiplier** (part of Extended Grid): GT Mode events and championships can run 1.25x to 10x their laps,
  for more time to work up from the back. Endurance races, licences and missions keep their length, and prize money
  doesn't change. Set it in the launcher or on the game's own Options screen.
- **Race options,** each GT4's own way unless you choose otherwise: every race with a rolling or a standing start,
  the long waits in missions 25 to 34 skipped (the other cars keep their head start), and ASM and TCS off in GT
  Mode without changing every car. In the launcher's Racing panel and on the game's own Options screen.
- **Steering wheels of any make,** with force feedback: Logitech, Thrustmaster, Fanatec, Simagic, Moza, Simucube
  and others. GT4 sees a Logitech Driving Force Pro, the wheel it was made for. Separate pedals, H-shifters,
  handbrakes and button boxes work alongside it, and every control can be bound in the launcher's Wheel tab.
  See [docs/WHEELS.md](docs/WHEELS.md).
- **Controllers, keyboard and mouse:** Xbox-style (XInput) controllers, the DualShock 4 and the DualSense, all
  with analogue triggers; keyboard driving, and the mouse in the menus and the pause menu. The sticks' deadzones can
  be set under Controller on the launcher's Enhancements tab.
- **Ultracam:** an extra chase view in the style of Forza Motorsport's, after GT4's own in the change-view cycle.
  Its settings page opens from the race pause menu and changes the view live.
- **GT3 camera:** GT4's own chase view follows the car as loosely as Gran Turismo 3's did, so the car turns in front of
  the camera in corners. By [Silent](https://github.com/CookiePLMonster). Off by default; switch it on in the launcher
  (Enhancements, Racing) or on the game's own Options screen (ReGPU, Cameras).
- **Cockpit view:** every car can be driven from its own driver's seat, after the bonnet view in the change-view cycle;
  made for VR and triple screens too. Closed cars, which GT4 leaves empty, get a steering wheel and live dials. The wheel can be a picture or
  3D model of your own, turning one to one with the real one (for VR: you see where its buttons are). The seat can be moved on its page in the pause menu (Tab / View). See [docs/COCKPIT.md](docs/COCKPIT.md).
- **Your own race cameras:** views you place off the car in a `cameras.ini` (helicopter, wheel, bumper looking back,
  whatever you like), added to the change-view cycle after the chase views. See [Your own cameras](#your-own-cameras).
- **Race gauge:** three analogue gauges to choose from in place of the chase view's digital revs, gear and speed. Off
  by default, on the launcher's Enhancements tab. Not in Spec II yet.
- **Look around** in races with the right stick.
- **Turn the cars in the showrooms**, the garage and Arcade's car selection with the right stick, and click
  it to zoom in or out. Two seconds after you let go, the car turns by itself again. Not in Spec II yet.
- **Rumble**, from GT4's own DualShock 2 vibration (Options > Vibration turns it off).
- **DualSense triggers:** the brake trigger stiffens with speed and throbs as the ABS works, and the throttle buzzes
  as the driven wheels slip. They work on L2 and R2 when GT4's controller options have the brake and the throttle
  there. Trigger effects on the launcher's Enhancements tab turns them off. Not in Spec II yet.
- **Settings in the game:** the game's own Options screen has a ReGPU section: graphics, enhancements and the wheel,
  most of it changing at once. Not in Spec II yet.
- **A race HUD of your own:** Race HUD and Race meters on that screen show or hide each part of it: course map,
  position, lap counter, lap times, speedometer, rev counter, gear, G meter, tyres, fuel and more.

### Launcher

- Graphics, enhancement, wheel and game settings in one place.
- **Fallbacks** (Graphics tab): the game is a 64-bit program from 0.8.0, with a new renderer. If either gives you
  trouble on your PC, **32-bit game** starts the 32-bit build the earlier releases had (`gt4pc-x86.exe`, installed
  beside `gt4pc.exe`, with the same settings, saves and mods), and **Older renderer** draws races the way 0.7.3 did.
- **Memory cards** (Saves tab): any number of cards, with backups, export, and copying a save from card to card.
  It imports PCSX2 memory cards and `.psu` saves, so a save from PCSX2 or a real PS2 carries on here.
- **Cheats** (Saves tab): infinite money, all licenses complete and everything unlocked in Arcade, switched on for
  each card. Turn one off and the card's own money, licenses and unlocks come back.
- **Gran Turismo 2 music** (Enhancements tab): an optional pack that adds GT2's nine menu songs to GT4's menus,
  beside GT4's own. Choose your own GT2 disc image, the GT Mode (Simulation) disc, as a `.cue`, `.bin` or `.iso`,
  and the launcher makes the songs from it. No GT2 music comes with the port. Not in Spec II.
- **Your own MIDI songs:** put `.mid` files in a folder named `midi` beside `gt4pc.exe` and GT4 plays them on the World
  Map, GT Mode's main menu, every other time you open it. The other menus keep their own music. GT4's own music player
  plays them, with GT4's own instruments, off your disc. Not in races, and not in Spec II.
- **Your own mp3 songs:** put `.mp3` files in a folder named `mp3` beside `gt4pc.exe` and they join the Jukebox Library
  (the music icon at the top right of the World Map), with the title, artist and genre from their tags, or from a file
  name like `Artist - Title.mp3`. Play them there, and add them to the Race or Slideshow playlist like GT4's own songs.
  Up to 63 songs, read when the game starts; a song whose file goes leaves the playlists. Not in Spec II.
- **Telemetry for SimHub:** revs, gear, speed, pedals, G-forces and more in Forza's Data Out layout, for dashboards
  and motion rigs (Settings tab, **Telemetry out (SimHub)**).
- **Discord status:** your Discord profile shows the menu you're in, or the course, car, lap and place in a race
  (Settings tab turns it off).
- **Mods that add cars, makers and rims,** in GT4 Revisited's form, installed from the Mods tab.
- **Updates** (Updates tab) and **bug reports** (Report tab).

## Performance

Measured on the developer's PC during development (a desktop CPU and a 12 GB graphics card), with the AI driving.
Your numbers will differ; they show what costs what.

| Test | Result |
|---|---|
| Tsukuba, 1920x1080 native, uncapped, 64-bit, by grid size | 6 cars 659 fps, 16 cars 604, 24 cars 593, 32 cars 380-480 |
| New renderer against the old one, Hong Kong | about 1.6 times the frame rate |
| 64-bit game against 32-bit, same uncapped race | 200-213 fps against 196-197 |
| Graphics memory, 16 cars at 6x render scale | 5.2 GB (12.2 GB before 0.8.0's fix), 103 fps |
| GTX 970 (4 GB), a race | 90 fps at 3x (1.75 GB), 72 fps at 4x (2.35 GB) |
| Car detail Ultra, 16 cars | about 25% slower than High; High costs nothing measurable |
| Lamp flare check made asynchronous (0.6.x), Seattle and Hong Kong | about 70 fps to about 200 |

What limits it:

- **Grid size** is the CPU: every car is physics, AI and sound work. Past about 48 cars even a fast PC can't always
  keep the race at full speed.
- **Uncapped frame rate** is mostly the translated VU1 code (the PS2's geometry processor), which builds every
  picture on one thread, then the graphics card at high render scales.
- **Graphics memory:** high render scales on ultrawide screens use a lot of it. If a race drops to a few frames a
  second after a minute, lower the internal resolution.
- Compare settings back to back: busy background programs and Windows' core sharing can move the frame rate by 30%.

## Gran Turismo 4 Spec II

The launcher's **Spec II** tab runs [Gran Turismo 4 Spec II](https://www.theadmiester.co.uk/specii/) as a second
game beside GT4, with the same graphics, wheel and PC controls, 360 Hz physics and uncapped races. Spec II is a
fan mod of the GT4 Online Public Beta, made by its own team.

Nothing from the beta or from Spec II comes with the port. You need two files of your own:

- the **GT4 Online Public Beta** disc image (NTSC-U, SCUS-97436): the plain `.iso`, not a pre-modded build.
  2,654,109,696 bytes, MD5 `3306538778dda2ded87ceaf52c944a98`;
- the **Spec II 1.10 (Full)** download from the Spec II team, as it comes (`.zip`).

Choose both in the Spec II tab and press **Make Spec II disc image** (it needs about 3.7 GB of free space; your
beta image is never changed), then **Play Spec II**. Spec II keeps its saves on its own memory card.

Arcade races work, and in GT Mode the dealers, GT Auto, Home, licence tests, races, and saving and loading.

## Known issues

- **Deep Forest Raceway reversed:** the picture turns white for a moment (reported on AMD graphics).
- **Split screen:** reported not to work, with the cars missing
  ([#2](https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/issues/2)).
- **The game closes straight after Play** ([#1](https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/issues/1)):
  0.5.2 works around memory that Kaspersky reserves inside the game. Not yet confirmed on a PC with Kaspersky. If
  yours still closes, please send a report from the Report tab.
- **Extended Grid:**
  - You hear the engines of the eight loudest cars around you.
  - Saved replays keep the first eight cars; pit crews and B-spec show the first six.
  - Saving partway through a championship and continuing later hasn't been tested with more than six cars.
- **Spec II:** only version 1.10 (Full) runs, as a 32-bit game with the older renderer. Championships, endurance
  races and the online-only pages are not yet tested.
- **Triple screens and VR** haven't been tried on real triple-screen or headset hardware yet.
- **Linux** has only run under Wine in WSL2 on a software Vulkan driver, not yet on a real Linux graphics driver.
- **GT Mode:** long championships and endurance races haven't been played through yet.
- **Wheels:** not every brand has been tried. If yours pulls the wrong way, turn on **Invert force feedback** in the
  Wheel tab; if a pedal, button or shifter is wrong, please send a report and say which devices you have.
- **Ultrawide:** split screen and photo mode stay 16:9.
- **Picture:** the brightest highlights are a few levels darker than on PCSX2, and some very minor graphical glitches
  remain.
- **Speed:** the fly-by before a race can drop frames on slower CPUs.
- **Sound:** levels and reverb haven't been compared with PCSX2 recordings yet.

## Credits

- **[zer0ducksgiven](https://github.com/zer0ducksgiven)**: creator and sole developer of this PC port, and a
  [contributor to gt4-decomp](https://github.com/gustavocanepa/gt4-decomp/pulls?q=is%3Apr+author%3Azer0ducksgiven+is%3Amerged).
- **[gt4-decomp](https://github.com/gustavocanepa/gt4-decomp)** by Gustavo Canepa and contributors (MIT).
  This port exists because of their work: a matching decompilation of GT4's engine, 98% of its functions,
  which is the game code this port compiles. Their project in turn builds on
  [OpenAdhoc](https://github.com/Nenkai/OpenAdhoc) and the
  [Gran Turismo Modding Hub](https://nenkai.github.io/gt-modding-hub/)'s format documentation, which this
  port also uses (the GT4 volume format, for one).
- **[ReGPU](https://github.com/zer0ducksgiven/ReGPU)** (MIT): the renderer's design and code
  ([third_party/regpu](third_party/regpu)).
- **[GT3 Revisited](https://github.com/matt-pulsipher/GT3-revisited)** (MIT), the engine of
  [GT4 Revisited](https://github.com/matt-pulsipher/GT4-revisited): the sound filters' table and design,
  how PCSX2 names the pictures of a texture pack, what the DualSense's triggers do, the idea and settings of
  your own race cameras
  ([third_party/gt3-revisited](third_party/gt3-revisited)), and the form of mods that add cars, with GT4 Revisited's
  code that reads them ([src/hal/gt4r](src/hal/gt4r)).
- **[Console Cheat Codes](https://github.com/CookiePLMonster/Console-Cheat-Codes)** by Silent (Adrian Zdanowicz, MIT):
  the GT3 camera's values ([third_party/silent-cheats](third_party/silent-cheats)).
- [PCSX2](https://pcsx2.net/): the reference the picture and sound were checked against. No PCSX2 code is
  used.
- [xxHash](https://github.com/Cyan4973/xxHash) by Yann Collet (BSD 2-Clause, [third_party/xxhash](third_party/xxhash)).
- [libchdr](https://github.com/rtissera/libchdr) by Romain Tisserand (BSD 3-Clause, with miniz, Zstandard and the
  LZMA SDK; [third_party/libchdr/NOTICE.txt](third_party/libchdr/NOTICE.txt)) for CHD disc images.
- [zlib](https://zlib.net/) (zlib licence), [Photino.NET](https://www.tryphotino.io/) (Apache 2.0) for
  the launcher.
- [TeX Gyre Adventor](https://www.gust.org.pl/projects/e-foundry/tex-gyre) by the GUST e-foundry (GUST Font
  License) for the PC font option.

## How it works

- **Game code:** gt4-decomp's C and C++ (`src/game`, imported at the revision in
  [src/game/decomp.lock](src/game/decomp.lock)), compiled with clang-cl for 64-bit Windows, with the 32-bit build
  of the same code beside it as a fallback ([docs/X64.md](docs/X64.md)). Functions the decomp
  doesn't have in C yet are recompiled from the PS2 code. Where the PS2
  and the PC disagree (calling conventions, float maths, 64-bit values) the fix is a per-function override in
  `src/game/override`; checkers in `tools/check_*.py` find each class of mismatch.
- **EE kernel and IOP:** threads, semaphores, interrupts and the IOP's servers (disc, memory card, sound,
  music streaming, pad) are native (`src/hal`).
- **Graphics:** the Graphics Synthesizer is replaced by a Direct3D 12 renderer; the VU1 microcode the game
  uploads is translated to native code (`tools/vu1_translate.py`).
- **Sound:** the SPU2 is reimplemented natively and mixed through WASAPI.
- **Spec II:** there is no decompilation of the beta, so `gt4pc-specii.exe` is a static recompilation of it on the
  same native hardware layer ([docs/SPEC-II-STAGE2.md](docs/SPEC-II-STAGE2.md)). Spec II's own code is read from
  your disc and interpreted while it runs.
- **Launcher:** `launcher/` is the settings and update app (C#, .NET 10, Photino/WebView2): resolution,
  display mode, image quality, the disc image, wheels, memory cards and backups, Spec II, and updates from this
  repository's releases.

[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) has the full design.

## Installing

Download `GT4-ReGPU-Setup-<version>.exe` from [Releases](https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/releases)
and run it. It installs per user (no administrator rights) and asks for your disc image, which must be
exactly this one:

| | |
|---|---|
| Game | Gran Turismo 4, USA (NTSC-U), version 1.01 |
| Serial | SCUS-97328 |
| Size | 5,314,478,080 bytes |
| SHA-1 | `5b1dbf056f45f8023e8e4958e6d7deb31fc64a47` |
| MD5 | `b179e241b9e696063a8c915f1bde78e1` |
| CRC32 | `d1d25931` |

The installer reads the whole image to check it (about a minute). Other versions and regions don't work:
the port is compiled from this disc's code. Your image stays where it is; the port reads it while it runs.

**CHD images** work too: MAME's compressed disc images, about 15% smaller here, made from the `.iso` with
`chdman createdvd -i "SCUS-97328 (1.01).iso" -o gt4.chd` (chdman comes with
[MAME](https://www.mamedev.org/release.html)). The installer checks one from the SHA-1 it records of the disc,
which is the table's, so it needs no full read. The port reads it through
[libchdr](https://github.com/rtissera/libchdr) (BSD-3-Clause). Spec II still needs `.iso` images.

Needs 64-bit Windows 10 or 11 and a Direct3D 12 GPU. The launcher uses Microsoft Edge WebView2, which the
installer downloads if it is missing.

Updates: the launcher's Updates tab checks this repository's releases and installs the newest
`GT4-<version>-patch.zip` over your install. Your saves (`memcard`) and settings (`gt4.ini`) are kept, and
uninstalling leaves them too. The Spec II tab downloads Spec II's game (`GT4-SpecII-<version>.zip`) itself. Problems: the launcher's Report tab sends a bug report with your `gt4.log`
(your Windows user and PC names are removed first).

Releases are built with `installer\build-release.ps1` (Inno Setup 6): it stages the port's own files only.

## Building

Needs Visual Studio 2022 Build Tools (C++ workload with the C++ Clang tools), CMake 3.25+, Ninja and
Python 3. The launcher needs the .NET 10 SDK.

1. Get the decomp at the pinned revision (see [docs/GAME-BUILD.md](docs/GAME-BUILD.md)):
   ```bat
   git clone https://github.com/gustavocanepa/gt4-decomp third_party\gt4-decomp
   git -C third_party\gt4-decomp checkout <commit in src\game\decomp.lock>
   ```
2. Build the game library and the executable:
   ```bat
   build64.cmd Release
   ```
   GAME-BUILD.md covers the game library steps (`tools/port_import.py`, `port_build.py`, `port_link.py`). The
   32-bit build is the same steps in a second checkout with `GT4_ARCH=x86` set and `build.cmd`
   ([docs/X64.md](docs/X64.md)); a release packs both (`installer\build-release.ps1 -Exe32 <its gt4pc.exe>`).
3. Build the launcher:
   ```bat
   dotnet build -c Release launcher\GT4Launcher
   ```

### Automated testing

The retail x64 build includes an opt-in localhost TCP automation server, Python SDK (`tools/gt4_auto.py`),
and unit + live E2E test suite (`bash tests/automation/run_all.sh`) for autonomous menu navigation,
direct race spawning, car/spline control, teleporting, deterministic stepping, snapshots, camera/screenshot
capture, and full telemetry/diagnostics. See [docs/AUTOMATED-TESTING.md](docs/AUTOMATED-TESTING.md).

## Running

Start the launcher, pick your disc image on the Play page and press Play. Or run the game directly:

```bat
build\Release\gt4pc.exe --boot "path\to\SCUS-97328 (1.01).iso"
```

Settings live in `gt4.ini` beside `gt4pc.exe` (the launcher edits it; see
[gt4.ini.example](gt4.ini.example)). Saves go to `memcard\port0` beside it (or the card picked on the launcher's Saves tab), in the PS2's
own format.
Alt+Enter toggles borderless fullscreen.

The main game settings (the launcher's Graphics and Enhancements tabs write them):

| Key | Values | |
|---|---|---|
| `profile` | `enhanced` (default), `original`, `original_hd` | base settings before individual overrides |
| `render_scale` | native, or 1 to 8 | internal resolution: native draws at the window's own resolution (the default); a number is times the PS2's 640x448 |
| `car_detail` | `original`, `high` (default), `ultra` | how far away race cars keep their detailed models: GT4's own distances, 3 times or 10 times them |
| `physics_hz` | 60 to 960, a multiple of 60 (default 360) | car physics steps a second; above 60, races run uncapped |
| `ultrawide` | `true`, `false` | races fill a screen wider than 16:9 |
| `race_gauge` | `original`, `console`, `sweep`, `heritage` | the chase view's revs, gear and speed: GT4's digital readout or an analogue gauge |
| `hud_map`, `hud_position`, `hud_lap`, `hud_clock`, `hud_lap_times`, `hud_speed`, `hud_revs`, `hud_gear`, `hud_g_meter`, `hud_tyres`, `hud_fuel`, `hud_aids`, `hud_pedals` | `true`, `false` | each part of the race HUD, shown or hidden |
| `grid_cars` | 6 to 64 (default 6) | Extended Grid: cars in every race |
| `lap_multiplier` | 1 to 10 (default 1) | Extended Grid: GT Mode events and championships run this many times their laps, to the nearest lap |
| `start_type` | `original` (default), `rolling`, `standing` | how Arcade races, GT Mode events and championships start; licences, missions and drag strips keep theirs |
| `skip_mission_wait` | `true`, `false` (default) | runs through the waits in missions 25 to 34 |
| `driving_aids` | `original` (default), `tcs`, `off` | ASM and TCS in GT Mode for every car, without changing the cars' settings |
| `gt3_camera` | `true`, `false` (default) | GT4's own chase view follows the car as loosely as GT3's did |
| `look_camera` | `true` (default), `false` | use the right stick to turn the race camera |
| `showroom_rotate` | `true` (default), `false` | the right stick turns the car on show in the dealerships, the garage and Arcade's car selection; clicking it zooms |
| `roofs_down` | `true` (default), `false` | convertibles race with their roofs down (the 77 cars GT4 has an open body for, its driver and dashboard included); `false`: as GT4, with two cars on the track at most |
| `stick_deadzone_left`, `stick_deadzone_right` | `auto` (default), or 0 to 50 | a controller stick's deadzone, in % of its travel; `auto` is about 25 for Xbox-style controllers and 10 for PlayStation ones |

Ultracam's keys (its pause-menu page writes them; values outside the ranges are clamped):

| Key | Default | Range | |
|---|---|---|---|
| `chase_camera` | `true` | | offered by change view (after GT4's chase view) |
| `chase_orbit` | `rear` | `rear`, `middle`, `front` | the point the camera swings round: the car's middle, or about its rear or front axle |
| `chase_fov` | 54 | 35 to 95 | vertical field of view, degrees (GT4's chase view: 48) |
| `chase_distance` | 3.3 | 3 to 14 | metres behind the car (GT4's chase view: about 5.9) |
| `chase_height` | 1.9 | 0.5 to 6 | metres above it (GT4's chase view: about 1.6) |
| `chase_tilt` | -6 | -10 to 25 | degrees further down than looking at the car |
| `chase_swing` | 75 | 0 to 100 | % of the heading lag shown: how far the camera swings out in turns |
| `chase_smoothing` | 10 | 0 to 100 | % how slowly the heading follows the car's (0 stiff, 100 loose) |
| `chase_look_ahead` | 3.25 | 0 to 10 | metres ahead of the orbit point the camera aims |
| `chase_speed_fov` | 12 | 0 to 25 | degrees wider at 250 km/h |
| `chase_speed_distance` | 0.9 | -2 to 4 | metres further back at 250 km/h |
| `chase_shake` | 65 | 0 to 100 | % high-speed shake |

The steering wheel's keys (the launcher's Wheel tab writes them):

| Key | Default | Range | |
|---|---|---|---|
| `wheel` | `auto` | `auto`, `off`, part of a name | the wheel: auto is the first steering wheel Windows lists |
| `wheel_rotation` | 900 | 90 to 2520 | the rotation the wheel's own driver is set to, degrees (GT4 steers as a 900 degree wheel) |
| `wheel_deadzone` | 0 | 0 to 20 | % of the steering travel around the centre |
| `wheel_steer` | `x` | an axis | the steering axis; `-x` turns it round |
| `wheel_throttle`, `wheel_brake`, `wheel_clutch` | `y`, `rz`, `s0` | an axis | the pedals: `x y z rx ry rz s0 s1`, with `+` or `-` in front for the way pressed (none: away from where the pedal rests at the start) |
| `ffb_gain` | 50 | 0 to 100 | % overall force feedback strength |
| `ffb_constant`, `ffb_damper`, `ffb_spring` | 100 | 0 to 200 | % of GT4's road and tyre forces, its damping and its centring spring |
| `ffb_invert` | `false` | true, false | the road and tyre forces push the other way (for a wheel that pulls the wrong way) |

Wheel, pedal, shifter and handbrake bindings are in `wheel_bindings.ini`, beside `gt4.ini`.

### Your own cameras

Race cameras of your own go in `cameras.ini` beside `gt4pc.exe`: copy
[cameras.ini.example](cameras.ini.example) (beside `gt4pc.exe` in a release) and edit it. Change view goes through GT4's
views as before; after GT4's chase view (and the Ultracam) come your cameras in the file's order. Each one is a
`[camera]` section: a mount (`follow`: behind the car, level, eased after its heading; `body`: fixed to the car,
pitching and rolling with it), the eye's place from the car's middle in metres (`x` right, `y` up, `z` back), the
view's `yaw`, `pitch` and `roll` in degrees, and its `fov`. The game reads the file again when it changes, so you
can edit a camera with a race running. The idea comes from GT3 Revisited's race cameras.

### Controls

| | Keyboard and mouse | Controller |
|---|---|---|
| Menus | Arrows / WASD move, Enter or Space Cross, X Circle, Esc or Backspace Triangle, F Square, Q/E L1/R1, Tab Select, P Start; the mouse points and clicks (a first click switches to it from the keyboard or controller), the wheel scrolls lists | D-pad and buttons |
| Driving | W / Up accelerate, S / Down brake, A / D or Left / Right steer, Space handbrake, E or Shift shift up, Q or Ctrl shift down, R reverse, C look back, V or Tab change view | Triggers (analogue), left stick |
| Look around; turn a showroom car (click to zoom) | | Right stick |
| Pause | Esc, P or Pause; then the mouse picks an option | Start |
| Ultracam page | In the pause menu: Tab opens it; Up/Down choose, Left/Right change, F resets a row, Esc or X goes back | View opens it; d-pad or left stick, X (Square) resets a row, B or Y goes back |

Any XInput controller, a DualShock 4 or a DualSense works as a DualShock 2. The PlayStation ones need no other
program, by USB or Bluetooth; with Steam or DS4Windows running they work through it as before, without the trigger
effects if that program hides the controller. With two controllers connected, the one you last used counts. A steering wheel drives as a Driving Force Pro: plug it in
before starting the game, and set it up on the launcher's Wheel tab. F9 saves the last pictures shown (a capture aid).

### Linux

A beta since 0.8.0: `GT4-ReGPU-Linux-<version>.tar.gz` on the release page holds the same 64-bit game, run through
Proton (or Wine), and the launcher built for Linux. `README-LINUX.md` inside says what it needs and what is Windows
only (the 32-bit fallback, HDR, ray-traced shadows, VR, triple screens, Spec II, Discord status). It has run menus and
races under Wine with VKD3D-Proton in WSL2, on a software Vulkan driver; it hasn't been tried on a real Linux graphics
driver yet. `tools/make_linux.py` builds the package; `tools/wine/setup.sh` and `tools/wine/run.sh` run a build in a
Wine prefix.

## Licence

The port's own code is MIT ([LICENSE](LICENSE)). Sources from gt4-decomp keep their MIT licence;
ReGPU's files are MIT ([third_party/regpu/LICENSE](third_party/regpu/LICENSE)), and so are the GT3 camera's values
([third_party/silent-cheats/LICENSE](third_party/silent-cheats/LICENSE)); zlib under the zlib licence; libchdr and
what it bundles under their own ([third_party/libchdr/NOTICE.txt](third_party/libchdr/NOTICE.txt));
TeX Gyre Adventor under the GUST Font License ([assets/fonts/GUST-FONT-LICENSE.txt](assets/fonts/GUST-FONT-LICENSE.txt)).
Gran Turismo is a trademark of Sony Interactive Entertainment.
