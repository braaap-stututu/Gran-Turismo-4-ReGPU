"""Where the game build finds LLVM and the Windows SDK, on a Windows or a Linux host (docs/GAME-BUILD.md).

LLVM: tools/llvm/bin, or the folder in GT4_LLVM. Windows names its tools *.exe; Linux doesn't.

The Windows SDK and MSVC headers and libraries the port's runtime is compiled against:
- GT4_WINSDK, or on a host other than Windows tools/winsdk: a folder that `xwin splat` made (linux/build.sh
  fetches it): crt/include, sdk/include/{um,shared,ucrt}, sdk/lib/um/<x86|x86_64>
- otherwise the installed Windows Kits and Visual Studio under Program Files (x86)
"""
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WINDOWS = os.name == "nt"


def llvm_bin():
    return Path(os.environ.get("GT4_LLVM") or ROOT / "tools" / "llvm" / "bin")


def llvm(tool):
    """An LLVM tool by its plain name (clang, lld-link, llvm-nm, llvm-lib, ...)."""
    return llvm_bin() / (tool + ".exe" if WINDOWS else tool)


def xwin_root():
    """The xwin splat to use, or None for the installed Windows SDK."""
    env = os.environ.get("GT4_WINSDK")
    if env:
        return Path(env)
    return None if WINDOWS else ROOT / "tools" / "winsdk"


def _program_files():
    return Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))


def include_dirs():
    """The Windows SDK's um, shared and ucrt headers, then MSVC's. Pass them with -idirafter: clang's own
    headers (its intrinsics above all) must answer first, as they do when clang finds these itself. MSVC's
    <emmintrin.h> declares _mm_* as functions that nothing defines."""
    x = xwin_root()
    if x is not None:
        dirs = [x / "sdk" / "include" / "um", x / "sdk" / "include" / "shared", x / "sdk" / "include" / "ucrt",
                x / "crt" / "include"]
        missing = [d for d in dirs if not d.is_dir()]
        if missing:
            sys.exit(f"Windows SDK headers not found in {x} ({missing[0]}): linux/build.sh fetches them, or set GT4_WINSDK")
        return [d.as_posix() for d in dirs]
    kits = _program_files() / "Windows Kits" / "10" / "Include"
    sdk = sorted(kits.iterdir(), reverse=True)[0] if kits.is_dir() else None
    if sdk is None:
        sys.exit("Windows SDK headers not found (Windows Kits 10)")
    msvc = next(iter(sorted((_program_files() / "Microsoft Visual Studio" / "2022").glob("*/VC/Tools/MSVC/*/include"),
                            reverse=True)), None)
    if msvc is None:
        sys.exit("MSVC headers not found")
    return [(sdk / "um").as_posix(), (sdk / "shared").as_posix(), (sdk / "ucrt").as_posix(), msvc.as_posix()]


def sdk_lib(name, arch="x86"):
    """A Windows SDK import library (um) for arch x86 or x64."""
    x = xwin_root()
    if x is not None:
        lib = x / "sdk" / "lib" / "um" / ("x86_64" if arch == "x64" else arch) / name
        if lib.exists():
            return str(lib)
        sys.exit(f"Windows SDK {arch} {name} not found in {x}")
    base = _program_files() / "Windows Kits" / "10" / "Lib"
    for ver in sorted(base.iterdir(), reverse=True):
        lib = ver / "um" / arch / name
        if lib.exists():
            return str(lib)
    sys.exit(f"Windows SDK {arch} {name} not found")


if __name__ == "__main__":  # what the build would use
    print("llvm   ", llvm_bin())
    print("headers", *include_dirs(), sep="\n  ")
