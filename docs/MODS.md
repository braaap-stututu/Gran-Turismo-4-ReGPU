# Mods

A mod here is a set of files that take the place of Gran Turismo 4's own: a car's model, a course, a sound, a menu's
text. The port reads them from a folder named `mods` beside `gt4pc.exe`. Your disc image is never changed, so taking a
mod out brings the game's own files back.

- Mods work in Gran Turismo 4 (SCUS-97328), from an `.iso` or a `.chd` image. They don't work in Spec II.
- They are read when the game starts. Changes need a restart.
- A file can be any size. It doesn't have to match the one it replaces.

## Installing a mod

In the launcher, open the **Mods** tab. Pick your disc image on the Play page first: the launcher uses
its list of files to know where a mod's files go.

| You have | Use |
| --- | --- |
| A `.zip` | **Add zip or files…**, as it is. Pick several zips to install several mods. |
| Loose files | **Add zip or files…**, and pick all of the mod's files together. They become one mod, and you name it. |
| A folder | **Add a folder…**, and pick the mod's own folder. |
| A `.7z` or `.rar` | Unpack it, then **Add a folder…**. |

The launcher finds each file's place from its folders, or from its name when it has none. GT4 uses some names many
times over (there are dozens of `rtext.rt2`), so it asks you when it can't tell. Files that aren't GT4's are left out,
and it says which.

Adding a mod whose name is already installed offers to replace the old one. That's how to update a mod.

In the list you can:

- **Switch a mod off** and on again. Its files are kept, in a folder named `mods_off`.
- **Remove** it, which deletes its files.
- See when two mods change the same file, and which one is used.

Close the game before adding, switching or removing mods.

### By hand

Give each mod its own folder in `mods`, with its files in the folders they have in GT4's archive:

```
gt4pc.exe
mods\
  Loud Jukebox\
    mod.ini
    projects\slide\US\rtext.rt2
  R34 engine\
    sound\...
```

Files can also go straight in `mods` without a mod's folder (`mods\projects\slide\US\rtext.rt2`), as in earlier test
builds. The launcher counts those but doesn't manage them.

### When two mods change the same file

One of them is used: the mod whose folder comes later in the alphabet. Files straight in `mods` come before any mod's.
To choose, switch the other mod off. (Renaming the folders works too, but a new version of a renamed mod installs beside
it instead of replacing it.)

### If a mod doesn't work

Open `gt4.log` beside `gt4pc.exe` and look for the lines that start with `mods:`. There is one for each file used, and
one for each file left out with the reason.

| The log says | Meaning |
| --- | --- |
| `<file> from <mod> (… bytes …)` | The file is in use. |
| `<file> is not a file in GT4.VOL: left out` | No file has that path on your disc. Check its name and folders. |
| `<file> is left out: <other> is used for the same file` | Another mod changes it too. |

If the game crashes or a car or menu looks broken, switch your mods off and turn them on one at a time. The game
trusts the files it's given: a damaged one, or one made for another version of GT4, can crash it.

## Making a mod

### Getting the game's files

GT4's cars, courses, menus and sounds are in one archive on the disc, `GT4.VOL`. `gt4pc.exe` can list what's in it and copy files
out. From a command prompt in its folder:

```
gt4pc.exe --list-files "C:\path\to\your disc.iso" "C:\work\files.txt"
gt4pc.exe --get-files "C:\path\to\your disc.iso" projects/slide/US "C:\work\files"
```

The first writes every path (about 18,000) to a text file. The second copies out one file, or a whole folder, to
`C:\work\files\projects\slide\US\…`. Use full paths for the output. Both run without a window and write what they did
to `gt4.log`.

### Changing them

- **Unpacked files.** The disc keeps most files compressed. `--get-files` unpacks them, and a mod should hold them
  unpacked: the port compresses those that need it when the game starts.
- **The same format.** The port doesn't convert anything. A `.png` can't stand in for a GT4 picture file: what you put
  in must be the kind of file GT4 expects there.
- **Only files the disc has.** A mod can replace files but can't add new ones.
- **Only in `GT4.VOL`.** The movies and the game's own program aren't in that list of files, so they can't be
  replaced.

To try your work, put it in a folder of its own in `mods` and start the game.

## Packaging a mod

Pack a `.zip` whose folders match GT4's, starting from the top folder in the archive (`projects`, `car`, `sound`, …):

```
Loud Jukebox.zip
  mod.ini
  readme.txt
  projects/slide/US/rtext.rt2
```

1. **Keep the full folders.** They are what tells the launcher where each file goes, so nobody is asked anything.
   Capital letters don't matter.
2. **One folder around it all is fine** (`Loud Jukebox/projects/…`). The launcher looks past it.
3. **One version per zip.** If there's a red and a blue version, make two zips. A zip with two files for the same
   place is refused.
4. **Put in only the files you changed.** Every extra file is one more that can clash with another mod.
5. **Use `.zip`**, not `.7z` or `.rar`, and don't put a zip inside the zip.
6. **Add a `mod.ini`** so that the launcher can show what it is.

### mod.ini

A plain text file at the top of the zip. Every line is optional:

```ini
name = Loud Jukebox
author = Your name
version = 1.0
description = Puts the Jukebox's button names in capitals.
```

`name` is what the mod is called in the launcher, and its folder in `mods`. Keep it the same from one version to the
next, so a new version replaces the old. Without it, the zip's file name is used. Keep the description to a sentence
or two.

A `.txt` or `.md` read-me is kept with the mod. Pictures and other files that aren't GT4's are left out.

### What doesn't go in a mod

| This | Goes here instead |
| --- | --- |
| Texture packs made for PCSX2 (`.png`, `.dds`) | The `textures` folder: **Graphics** in the launcher |
| Songs for the Jukebox (`.mp3`) | The `mp3` folder: **Enhancements**, **Sound** |
| MIDI songs for the World Map (`.mid`) | The `midi` folder: **Enhancements**, **Sound** |
| Race cameras | `cameras.ini` beside `gt4pc.exe` (see `cameras.ini.example`) |
| PCSX2 cheats and patches (`.pnach`) | Not supported: they change the PS2 program, which this port doesn't run |
| Disc patches (`.xdelta`) and whole disc images | Not supported: share the changed files instead |

### Before you share it

- Install your own zip with the launcher and check that the `mods:` lines in the log list every file.
- Say in the read-me what it changes.
- Share only what you made or have permission to share. A mod shouldn't be a way to hand out GT4's own files.

## For AI agents and scripts

The launcher does everything its Mods tab does from the command line too, without opening a window or asking anything.
To have an AI assistant make or install a mod, point it at this file: a copy is in the game's folder, beside
`gt4pc.exe`.

```
launcher\GT4Launcher.exe mods <command> …
```

| Command | What it does |
| --- | --- |
| `mods list` | The mods installed, the folders they are in, the game's folder and the disc image. Start here. |
| `mods files [text]` | The disc's files whose path has this text in it. |
| `mods get <path in GT4.VOL> <folder>` | Copies a file, or a folder of files, off the disc, unpacked. |
| `mods check <zip, folder or files>` | Where each file would go, what would be left out, and warnings. Changes nothing. |
| `mods install <zip, folder or files>` | Installs it. `--replace` allows it to take the place of a mod of the same name. |
| `mods on <mod>`, `mods off <mod>`, `mods remove <mod>` | By the `name` that `mods list` gives. `remove` deletes the mod's files. |
| `mods log` | The lines about mods from the game's last run. |

More options: `--name <name>` names a mod made of loose files. `--place <file>=<path in GT4.VOL>` says where a file
goes when GT4 uses its name more than once, and can be given several times. `--out <file>` also writes the answer to
a file.

The answer is one JSON object on standard output, with `ok` true or false and an `error` in plain words.

| Exit code | Meaning |
| --- | --- |
| 0 | Done. |
| 1 | It failed. `error` says why. |
| 2 | The command was wrong. `commands` lists the right ones. |
| 3 | It needs a decision. `needs` is `place` (choose from `places`, pass `--place`), `name` (pass `--name`) or `replace` (pass `--replace`). |

The launcher is a window program, so PowerShell only waits for it and shows its answer when the output is piped:

```powershell
& .\launcher\GT4Launcher.exe mods list | Out-String
```

### A whole mod, step by step

This one changes the Jukebox's "Play song" hint to capitals. Run it in the game's folder, and use a work folder
outside `mods`.

```powershell
$mods = ".\launcher\GT4Launcher.exe"
& $mods mods files slide/US | Out-String
& $mods mods get projects/slide/US/rtext.rt2 C:\work\disc | Out-String

# Edit a copy: C:\work\Loud Jukebox\projects\slide\US\rtext.rt2, "Play song" -> "PLAY SONG" (same length, bytes).
# Add C:\work\Loud Jukebox\mod.ini with a name, author and version.

& $mods mods check "C:\work\Loud Jukebox" | Out-String
& $mods mods install "C:\work\Loud Jukebox" | Out-String
```

To share it, zip what is inside `Loud Jukebox` and run `mods check` on the zip.

### Testing without a window

`gt4pc.exe` can run hidden and silent, take pictures and stop by itself. Set these environment variables, then run
`gt4pc.exe --boot "<disc image>"` from an empty folder:

| Variable | Use |
| --- | --- |
| `GT4_HIDDEN=1` | No window, no sound. |
| `GT4_RUN_SECONDS=58` | Stop after that many seconds. |
| `GT4_SHOT=20,40,57` | At those seconds, save the picture as `frame_20.png` and so on, in the current folder. |
| `GT4_INPUT=29:up,32:right,35:cross*0.5` | Press buttons: `<second>:<button>`, and `*<seconds>` to hold one. Buttons: `up down left right cross circle square triangle l1 r1 l2 r2 l3 r3 start select`. |
| `GT4_MEMCARD=C:\work\card` | Another memory card folder. **Always set it**, to an empty folder or a copy, so the test can't change the player's save. |
| `GT4_LOG_DIR=C:\work\run` | Where `gt4.log` goes (the folder must exist). |
| `GT4_MODS_DIR=C:\work\mods` | Another mods folder, to try a mod without installing it. It holds a folder per mod, as `mods` does. |

An exit code of 0 means the run ended normally. Then look at the `mods:` lines in `gt4.log` and at the pictures. A
`FATAL` line in the log is a crash.

### Rules for agents

- Run `mods check` before `mods install`, and read `left` (files left out) and `warnings`.
- Ask the player before `--replace` or `remove`, and don't guess a `--place`: a wrong one can crash the game.
- Close nothing yourself. If the game is running, `install`, `on`, `off` and `remove` fail and say so.
- Never change the disc image, the player's `memcard` folder, or files in `mods` that belong to another mod.
- The formats of GT4's files aren't documented here. Change bytes you can account for, keep the rest as they were, and
  test the result in the game.
