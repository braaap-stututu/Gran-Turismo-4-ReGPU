# Gran Turismo 4 ReGPU on Linux (Proton)

This is the same `gt4pc.exe` as the Windows release, run through Proton. Direct3D 12 goes through
vkd3d-proton, and Microsoft's `d3dcompiler_47.dll` (included) compiles the renderer's shaders, which
Wine's own shader compiler can't all do.

Nothing from the game is included. You need your own disc image of **Gran Turismo 4 (USA, SCUS-97328,
v1.01)**, as an `.iso` or a `.chd`, the same one the Windows installer asks for.

## Requirements

- Steam with **Proton Experimental** (or Proton 9, 10 or 11, or GE-Proton) installed. In Steam: Library, search
  "Proton Experimental", Install. Without Proton, `wine` on the PATH is used (Wine 9 or newer, with
  vkd3d-proton in its prefix for Direct3D 12).
- A Vulkan GPU driver (Mesa for AMD and Intel, the proprietary driver for NVIDIA).
- For the launcher: WebKitGTK 4.1 and GTK 3 and libnotify (`libwebkit2gtk-4.1-0 libnotify4` on Ubuntu and Debian; on most desktops already). Optional:
  `xdg-utils` (Open folder buttons), `zenity` (error boxes), `xrandr` (the resolution list),
  `fontconfig` (the font list).

## Install

```sh
tar xzf GT4-ReGPU-Linux-<version>.tar.gz
cd GT4-ReGPU-Linux
./launcher/GT4Launcher
```

Pick your disc image on the Play page, then Play. `./play.sh /path/to/GT4.iso` starts the game straight
away, without the launcher (it remembers the image in `gt4.ini`).

Everything of yours stays in this folder, as on Windows: `gt4.ini`, the memory cards (`memcard`), mods,
texture packs, music and the logs (`gt4.log`; a game started from the launcher also leaves `proton.log`, what
Proton said, while `./play.sh` prints that to the terminal). Proton's prefix is
`~/.gt4-linux/compatdata` (`GT4_COMPATDATA` or `GT4_LINUX_HOME` move it); nothing of yours is kept there.

The first start compiles the renderer's shaders (a few seconds). Later starts reuse them. `gt4.log` says which
compiler did it: `shaders compile with d3dcompiler_47 10.0...` is Microsoft's. If it says Wine's own, the new renderer
stays off and the race HUD's numbers are missing: `d3dcompiler_47.dll` isn't beside `gt4pc.exe` or isn't preferred
(`WINEDLLOVERRIDES=d3dcompiler_47=n`). The shader cache is kept per compiler, so nothing one made is used with the other.

## Launcher

`launcher/GT4Launcher` is the Windows launcher built for Linux: the same pages and code. It runs natively
and starts the game through Proton, as `play.sh` does (`PROTON`, `GT4_COMPATDATA` and `GT4_LINUX_HOME` work
the same). Not on Linux: HDR output, ray-traced car shadows, VR, triple screens, Spec II and the 32-bit
game. Updating from the launcher isn't there yet: unpack the new release over this folder (your `gt4.ini`,
cards and mods are kept).

The launcher starts the game it finds as `../gt4pc.exe` (or the first `gt4pc.exe` going up from its folder), and
only with Microsoft's `d3dcompiler_47.dll` of the same architecture beside it: otherwise it says what is missing
instead of starting a game that draws wrong. It keeps a menu entry (`~/.local/share/applications/gt4-regpu-launcher.desktop`)
that runs it; `GT4_DESKTOP_EXEC` set when it starts is run by that entry instead (`linux/build.sh run` sets it, so
that the menu builds the checkout before it starts the launcher).

## Building from source

`linux/build.sh` builds the 64-bit `gt4pc.exe` from a checkout on Linux, as `build64.cmd` does on Windows
(`docs/GAME-BUILD.md`, `docs/X64.md`): the game code through `tools/port_import.py`, `port_build.py` and
`port_link.py`, then CMake with clang-cl, cross-compiling for Windows (`cmake/linux-x64.cmake`). The Linux
launcher is built too, and both go into a game folder laid out as this release is (`tools/make_linux.py --into`).

```sh
GT4_DISC=/path/to/GT4.iso linux/build.sh   # the first time: the game's code is read from the disc
linux/build.sh run                          # build what changed, then start the launcher
```

The first run fetches the toolchain into `tools/` (git-ignored; about 2 GB to download, checked against the
checksums in `linux/toolchain.env`): LLVM for Linux, the MSVC CRT and Windows SDK (by xwin, which asks you to
accept Microsoft's licence; `XWIN_ACCEPT_LICENSE=true` accepts it), Microsoft's `d3dcompiler_47.dll` and, without
a .NET 10 SDK installed, the .NET SDK. It needs `python3`, `cmake` 3.25 or newer, `ninja`, `git`, `curl`,
`zstd` and `cabextract` (or `7z`). Building the game code takes about 10 minutes the first time, seconds after.

The game folder is `build/linux-game` (`GT4_GAME_DIR` moves it): `gt4.ini`, the cards and caches there are kept
from build to build. `linux/build.sh run` leaves the launcher's menu entry running `linux/build.sh run` again,
so the menu always starts the game as the checkout is. `linux/build.sh rebuild` compiles all the game code again
(after a header change), `linux/build.sh help` lists the rest. `tests/linux`, `tests/shadercompiler` and
`tests/launcher` check the Linux parts; `.github/workflows/linux.yml` runs them on every pull request.

## Steam / Steam Deck

Add `gt4pc.exe` as a non-Steam game, then in its Properties:

- Compatibility: force **Proton Experimental**.
- Launch options: `WINEDLLOVERRIDES="d3dcompiler_47=n" %command% --boot "Z:/path/to/your/GT4.iso"`

## Controllers

Discord status (Windows) is left out: the game under Proton can't reach Linux Discord's socket by itself. With a
Wine Discord IPC bridge in the prefix, `discord_status = 1` in `gt4.ini` turns it on.

Xbox-style pads and keyboards work as on Windows. A DualSense's trigger effects need Proton to hand the pad
over as a raw HID device: `PROTON_ENABLE_HIDRAW=0x054C/0x0CE6` (DualSense; `0x054C/0x0DF2` for the Edge) and
read access to `/dev/hidraw*` (a udev rule). Wheels go through Wine's DirectInput.

## Known gaps

Checked: the game under Wine 10 with vkd3d-proton (menus and races). Not yet checked on real hardware
with Proton: please report what works and what doesn't on GitHub, with `gt4.log` and `proton.log` (or the end
of the terminal output from `./play.sh`).
