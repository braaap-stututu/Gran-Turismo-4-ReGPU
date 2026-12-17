#!/bin/sh
# Starts Gran Turismo 4 ReGPU through Proton (or Wine), without the launcher. Any GT4_* variable passes through.
#
#   ./play.sh                       the disc image the launcher picked (gt4.ini's disc)
#   ./play.sh /path/to/GT4.iso      that image (and remembers it in gt4.ini if none is set)
#   PROTON=/path/to/proton ./play.sh
#
# Wine's own d3dcompiler_47 can't compile some of the renderer's shaders, so Microsoft's, shipped beside
# gt4pc.exe, is preferred with WINEDLLOVERRIDES.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
HOME_DIR=${GT4_LINUX_HOME:-$HOME/.gt4-linux}
COMPAT=${GT4_COMPATDATA:-$HOME_DIR/compatdata}
INI="$HERE/gt4.ini"

DISC=$1
[ $# -gt 0 ] && shift
if [ -z "$DISC" ] && [ -f "$INI" ]; then
    # (as the game reads it: '#' starts a comment; the launcher writes CRLF lines on Windows)
    DISC=$(sed -n 's/^[[:space:]]*disc[[:space:]]*=[[:space:]]*//p' "$INI" | tail -n 1 | tr -d '\r' | sed 's/#.*//; s/[[:space:]]*$//')
fi
[ -n "$DISC" ] || { echo "play.sh: no disc image yet: ./play.sh /path/to/your/GT4.iso (or pick it in the launcher)" >&2; exit 1; }
case "$DISC" in [Zz]:*) DISC=$(printf %s "${DISC#??}" | tr '\\' '/') ;; esac
[ -f "$DISC" ] || { echo "play.sh: $DISC isn't there" >&2; exit 1; }
case "$DISC" in *'#'*) echo "play.sh: the game can't read a path with # in it: move or rename the image" >&2; exit 1 ;; esac
DISC=$(cd "$(dirname "$DISC")" && pwd)/$(basename "$DISC")
if ! grep -qs '^[[:space:]]*disc[[:space:]]*=' "$INI"; then
    [ -s "$INI" ] && [ -n "$(tail -c 1 "$INI")" ] && echo >> "$INI" # (a last line without its newline)
    printf 'disc = %s\n' "$DISC" >> "$INI"
fi
WINDISC="Z:$(printf %s "$DISC" | tr '/' '\\')"

# (each $(...) ends in true: under set -e a last test that failed inside one stopped the script)
# Proton: Experimental, 11, 10 or 9 in any Steam library (libraryfolders.vdf: another drive, a Steam Deck's
# card), else the newest GE-Proton in compatibilitytools.d
if [ -z "$PROTON" ]; then
    STEAMS="$HOME/.local/share/Steam $HOME/.steam/steam $HOME/.steam/root $HOME/.var/app/com.valvesoftware.Steam/data/Steam"
    LIBS=$(for s in $STEAMS; do echo "$s"; [ -f "$s/steamapps/libraryfolders.vdf" ] && sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$s/steamapps/libraryfolders.vdf"; done; true)
    for name in "Proton - Experimental" "Proton 11.0" "Proton 10.0" "Proton 9.0"; do
        PROTON=$(printf '%s\n' "$LIBS" | while IFS= read -r lib; do [ -x "$lib/steamapps/common/$name/proton" ] && { echo "$lib/steamapps/common/$name/proton"; break; }; done; true)
        [ -n "$PROTON" ] && break
    done
    if [ -z "$PROTON" ]; then
        for s in $STEAMS; do
            for d in $(ls -d "$s"/compatibilitytools.d/GE-Proton* 2>/dev/null | sort -r); do
                [ -x "$d/proton" ] && { PROTON="$d/proton"; break 2; }
            done
        done
    fi
fi
export WINEDLLOVERRIDES="d3dcompiler_47=n${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"
cd "$HERE"
if [ -n "$PROTON" ] && [ -x "$PROTON" ]; then
    mkdir -p "$COMPAT"
    STEAM_COMPAT_CLIENT_INSTALL_PATH=${STEAM_COMPAT_CLIENT_INSTALL_PATH:-$HOME/.steam/steam} \
    STEAM_COMPAT_DATA_PATH=$COMPAT \
        exec "$PROTON" run "$HERE/gt4pc.exe" --boot "$WINDISC" "$@"
fi
WINE=${GT4_WINE:-$(command -v wine || true)}
[ -n "$WINE" ] || { echo "play.sh: no Proton or Wine found: install Proton Experimental in Steam, or set PROTON=/path/to/proton" >&2; exit 1; }
exec "$WINE" "$HERE/gt4pc.exe" --boot "$WINDISC" "$@"
