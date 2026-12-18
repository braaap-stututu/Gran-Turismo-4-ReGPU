#!/usr/bin/env bash
# GT4 ReGPU from this checkout, built on Linux: the 64-bit gt4pc.exe (as build64.cmd builds it on Windows: the game
# code through tools/port_*.py, then CMake with clang-cl, cross-compiled here) and the Linux launcher, put together
# into a game folder laid out as the Linux release is (tools/make_linux.py). The launcher there starts that game.
#
#   linux/build.sh [build]   fetch what is missing (once), build what changed, update the game folder
#   linux/build.sh run       the same, then start the launcher; its menu entry then runs this again, so the menu
#                            always starts the game as the checkout is
#   linux/build.sh setup     only fetch the toolchain (LLVM, Windows SDK, d3dcompiler_47.dll, .NET SDK)
#   linux/build.sh rebuild   compile all the game code again (after a header or toolchain change, docs/GAME-BUILD.md)
#
# Environment:
#   GT4_GAME_DIR  the game folder (default build/linux-game). gt4.ini, memory cards and caches there are kept.
#   GT4_DISC      the Gran Turismo 4 disc image the game's code is read from, the first time (default: the disc
#                 picked in the launcher, the game folder's gt4.ini)
#   XWIN_ACCEPT_LICENSE=true  accept Microsoft's licence for the MSVC CRT and Windows SDK without xwin's prompt
#
# Needs: python3, cmake 3.25+, ninja, git, curl, tar, zstd, sha256sum, sha512sum, cabextract or 7z. The .NET 10
# SDK is used when installed, else fetched. Fetched once into tools/ (git-ignored), each against a pinned checksum:
#   tools/llvm          LLVM (docs/GAME-BUILD.md), its Linux build: the compiler of the game code and of gt4pc.exe
#   tools/winsdk        the MSVC CRT and Windows SDK for x64, by xwin (the newest Visual Studio 2022 manifest has)
#   tools/d3dcompiler   Microsoft's d3dcompiler_47.dll (Windows SDK Redist): under Proton the shaders need it, Wine's
#                       own can't build them all (linux/README-LINUX.md)
#   tools/dotnet        the .NET SDK, only without a .NET 10 SDK installed
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
ROOT=$(cd "$HERE/.." && pwd -P)
TOOLS=$ROOT/tools
DL=$TOOLS/dl
BUILD=$ROOT/build/linux
GAME_DIR=${GT4_GAME_DIR:-$ROOT/build/linux-game}
case "$GAME_DIR" in /*) ;; *) GAME_DIR=$PWD/$GAME_DIR ;; esac

# the toolchain's versions and checksums (also the key of the CI's cache of it, .github/workflows/linux.yml)
# shellcheck source=linux/toolchain.env
. "$HERE/toolchain.env"

say() { echo "build.sh: $*"; }
die() {
    echo "build.sh: $*" >&2
    # (from the menu entry there is no terminal to read)
    [ -t 2 ] || notify-send -a "GT4 ReGPU" "GT4 ReGPU: the build failed" "$*" 2>/dev/null || true
    exit 1
}
need() { for t in "$@"; do command -v "$t" >/dev/null || die "$t is needed: install it with your distribution's packages"; done; }
# url file sha-command sum: downloads into tools/dl and checks it
fetch() {
    mkdir -p "$DL"
    local progress=-sS
    [ -t 2 ] && progress=--progress-bar
    curl -fL --retry 3 "$progress" -o "$DL/$2.part" "$1" || die "download failed: $1"
    [ "$($3 "$DL/$2.part" | cut -d' ' -f1)" = "$4" ] || { rm -f "$DL/$2.part"; die "$2: wrong checksum"; }
    mv "$DL/$2.part" "$DL/$2"
}

# ------------------------------------------------------------------------------------------------ toolchain
llvm_ok() { [[ "$("$TOOLS/llvm/bin/clang" --version 2>/dev/null || true)" == *"clang version $LLVM_VERSION"[[:space:]]* ]]; }

setup_llvm() {
    llvm_ok && return
    [ -e "$TOOLS/llvm" ] && die "tools/llvm is not LLVM $LLVM_VERSION for Linux: move it away and this fetches it"
    say "LLVM $LLVM_VERSION (once: 1.2 GB to download)"
    fetch "https://github.com/llvm/llvm-project/releases/download/llvmorg-$LLVM_VERSION/$LLVM_TAR" "$LLVM_TAR" sha256sum "$LLVM_SHA256"
    rm -rf "$TOOLS/llvm.new" && mkdir -p "$TOOLS/llvm.new"
    local p=LLVM-$LLVM_VERSION-Linux-X64
    # just what the build runs (the whole release is 8 GB unpacked)
    zstd -dc --long=31 "$DL/$LLVM_TAR" | tar -xf - -C "$TOOLS/llvm.new" --strip-components=1 --wildcards \
        "$p/bin/clang-${LLVM_VERSION%%.*}" "$p/bin/clang" "$p/bin/clang-cl" "$p/bin/lld" "$p/bin/lld-link" "$p/bin/llvm-nm" \
        "$p/bin/llvm-ar" "$p/bin/llvm-lib" "$p/bin/llvm-rc" "$p/bin/llvm-mt" "$p/lib/clang/*" || die "LLVM did not unpack"
    mv "$TOOLS/llvm.new" "$TOOLS/llvm" && rm -f "$DL/$LLVM_TAR"
}

setup_winsdk() {
    [ -d "$TOOLS/winsdk/crt/include" ] && [ -d "$TOOLS/winsdk/sdk/lib/um/x86_64" ] && return
    say "the MSVC CRT and Windows SDK for x64 (once: 0.6 GB to download)"
    fetch "https://github.com/Jake-Shadle/xwin/releases/download/$XWIN_VERSION/$XWIN_TAR" "$XWIN_TAR" sha256sum "$XWIN_SHA256"
    tar -xzf "$DL/$XWIN_TAR" -C "$DL" --strip-components=1 "${XWIN_TAR%.tar.gz}/xwin" || die "xwin did not unpack"
    rm -rf "$TOOLS/winsdk.new"
    # (xwin asks to accept Microsoft's licence, unless XWIN_ACCEPT_LICENSE=true)
    "$DL/xwin" --arch x86_64 --cache-dir "$DL/xwin-cache" splat --output "$TOOLS/winsdk.new" || die "xwin failed"
    rm -rf "$TOOLS/winsdk" && mv "$TOOLS/winsdk.new" "$TOOLS/winsdk"
    rm -rf "${DL:?}/xwin-cache" "$DL/xwin" "$DL/${XWIN_TAR:?}"
}

setup_d3dcompiler() {
    local out=$TOOLS/d3dcompiler/x64/d3dcompiler_47.dll
    [ -f "$out" ] && [ "$(sha256sum "$out" | cut -d' ' -f1)" = "$D3D_SHA256" ] && return
    say "Microsoft's d3dcompiler_47.dll (once)"
    fetch "$D3D_URL" d3dcompiler.cab sha256sum "$D3D_CAB_SHA256"
    rm -rf "$DL/d3d" && mkdir -p "$DL/d3d" "$(dirname "$out")"
    # (cabextract warns of bytes past the cab's end: the DLL's checksum below is what counts)
    if command -v cabextract >/dev/null; then cabextract -q -F "$D3D_FILE" -d "$DL/d3d" "$DL/d3dcompiler.cab" 2>/dev/null
    elif command -v 7z >/dev/null; then 7z e -y -o"$DL/d3d" "$DL/d3dcompiler.cab" "$D3D_FILE" >/dev/null
    else die "cabextract (or 7z) is needed to unpack d3dcompiler_47.dll"; fi
    [ "$(sha256sum "$DL/d3d/$D3D_FILE" | cut -d' ' -f1)" = "$D3D_SHA256" ] || die "d3dcompiler_47.dll: wrong checksum"
    mv "$DL/d3d/$D3D_FILE" "$out" && rm -rf "$DL/d3d" "$DL/d3dcompiler.cab"
}

dotnet_sdk() { # a dotnet with a .NET 10 SDK
    local d
    for d in "${DOTNET:-}" "$(command -v dotnet || true)" "$TOOLS/dotnet/dotnet"; do
        [ -n "$d" ] && [ -x "$d" ] && grep -q '^10\.' <<< "$("$d" --list-sdks 2>/dev/null || true)" && { echo "$d"; return; }
    done
    return 1
}

setup_dotnet() {
    dotnet_sdk >/dev/null && return
    say ".NET SDK $DOTNET_VERSION into tools/dotnet (once: no .NET 10 SDK installed)"
    fetch "$DOTNET_URL" dotnet-sdk.tar.gz sha512sum "$DOTNET_SHA512"
    rm -rf "$TOOLS/dotnet" && mkdir -p "$TOOLS/dotnet"
    tar -xzf "$DL/dotnet-sdk.tar.gz" -C "$TOOLS/dotnet" || die ".NET SDK did not unpack"
    rm -f "$DL/dotnet-sdk.tar.gz"
}

setup_decomp() {
    local want dir=$ROOT/third_party/gt4-decomp
    want=$(sed -n 's/^commit = //p' "$ROOT/src/game/decomp.lock")
    [ -d "$dir/.git" ] || git clone -q --no-checkout https://github.com/gustavocanepa/gt4-decomp "$dir" || die "could not clone gt4-decomp"
    if [ "$(git -C "$dir" rev-parse HEAD 2>/dev/null)" != "$want" ]; then
        git -C "$dir" cat-file -e "$want^{commit}" 2>/dev/null || git -C "$dir" fetch -q origin || die "could not fetch gt4-decomp"
        git -C "$dir" checkout -q "$want" || die "could not check out gt4-decomp $want (src/game/decomp.lock)"
    fi
}

setup() {
    need python3 cmake ninja git curl tar zstd sha256sum sha512sum
    setup_llvm
    setup_winsdk
    setup_d3dcompiler
    setup_dotnet
    rmdir "$DL" 2>/dev/null || true
}

# ------------------------------------------------------------------------------------------------ build
disc() {
    local d=${GT4_DISC:-}
    if [ -z "$d" ] && [ -f "$GAME_DIR/gt4.ini" ]; then # (as play.sh reads it)
        d=$(sed -n 's/^[[:space:]]*disc[[:space:]]*=[[:space:]]*//p' "$GAME_DIR/gt4.ini" | tail -n 1 | tr -d '\r' | sed 's/#.*//; s/[[:space:]]*$//')
        case "$d" in [Zz]:*) d=$(printf %s "${d#??}" | tr '\\' '/') ;; esac
    fi
    [ -n "$d" ] && [ -f "$d" ] || die "the game's code is read from your disc image the first time: GT4_DISC=/path/to/GT4.iso linux/build.sh"
    echo "$d"
}

# a command whose output goes to build/linux/step.log: its last line shown, or the end of the log when it fails
step() {
    "$@" > "$BUILD/step.log" 2>&1 || { tail -n 30 "$BUILD/step.log" >&2; die "$* failed (build/linux/step.log)"; }
    tail -n 1 "$BUILD/step.log"
}

# the checkout's files as they are now (tracked and new, not ignored), as a git tree: what the game code is made from
tree() {
    local index
    index=$(mktemp)
    cp "$(git -C "$ROOT" rev-parse --git-path index)" "$index" 2>/dev/null || true
    GIT_INDEX_FILE=$index git -C "$ROOT" add -A >/dev/null 2>&1 && GIT_INDEX_FILE=$index git -C "$ROOT" write-tree
    rm -f "$index"
}

build() {
    local force=${1:-}
    setup
    setup_decomp
    cd "$ROOT"
    export GT4_ARCH=x64
    mkdir -p "$BUILD"
    # the game's code image (CORE.GT4 on the disc) and its kernel calls (docs/GAME-BUILD.md)
    if [ ! -f build/core/ram.bin ] || [ ! -s build/core/syscalls.txt ]; then
        say "the game's code from the disc"
        local d
        d=$(disc) || exit 1
        step python3 tools/core_dump.py "$d"
        python3 tools/syscalls.py > build/core/syscalls.txt.new || die "tools/syscalls.py failed"
        mv build/core/syscalls.txt.new build/core/syscalls.txt
    fi
    # The game library from gt4-decomp: tools/port_import.py, port_build.py, port_link.py. Skipped when nothing they
    # read changed (they would find that out too, in ~20 s).
    local t key
    t=$(tree) || die "git could not read the checkout"
    key="$(git rev-parse "$t:src" "$t:tools" | tr '\n' ' ')$(git -C third_party/gt4-decomp rev-parse HEAD) $LLVM_VERSION"
    if [ -n "$force" ] || [ "$(cat "$BUILD/game.key" 2>/dev/null)" != "$key" ] || [ ! -f build/game/gt4game.lib ]; then
        say "the game code (the first time about 10 minutes)"
        step python3 tools/port_import.py
        step python3 tools/port_build.py ${force:+"$force"}
        step python3 tools/port_link.py
        [ -f build/game/gt4game.lib ] || die "tools/port_link.py made no build/game/gt4game.lib"
        echo "$key" > "$BUILD/game.key"
    fi
    [ -n "$force" ] && rm -rf "$BUILD/CMakeCache.txt" "$BUILD/CMakeFiles"
    if [ ! -f "$BUILD/build.ninja" ]; then
        cmake -S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/linux-x64.cmake" >/dev/null ||
            die "CMake failed"
    fi
    say "gt4pc.exe"
    step cmake --build "$BUILD" --target gt4pc
    local dotnet
    dotnet=$(dotnet_sdk) || die "no .NET 10 SDK"
    DOTNET=$dotnet step python3 tools/make_linux.py --into "$GAME_DIR" --exe "$BUILD/gt4pc.exe"
    say "built $(git rev-parse --short HEAD)$([ -n "$(git status --porcelain)" ] && echo ', with changes') into $GAME_DIR"
}

run() {
    if [ ! -t 1 ]; then # (the menu entry: no terminal) the output into a log
        mkdir -p "$BUILD"
        local rc=0
        set +e
        (set -e; build) > "$BUILD/build.log" 2>&1
        rc=$?
        set -e
        [ $rc = 0 ] || die "see $BUILD/build.log"
    else
        build
    fi
    # the menu entry the launcher writes (Platform.DesktopEntry) runs this again
    export GT4_DESKTOP_EXEC="env GT4_GAME_DIR=\"$GAME_DIR\" \"$HERE/build.sh\" run"
    exec "$GAME_DIR/launcher/GT4Launcher"
}

case "${1:-build}" in
    build) build ;;
    run) run ;;
    setup) setup ;;
    rebuild) build --force ;;
    help | -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//' ;;
    *) die "unknown command $1 (linux/build.sh help)" ;;
esac
