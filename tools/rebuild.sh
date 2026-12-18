#!/bin/bash
# The edit-build loop, each stage timed:
#   import overrides -> compile changed sources -> [recompile natives] -> link lib -> link exe.
# Usage: bash tools/rebuild.sh [--recomp] [--full]   (--recomp: re-run tools/gen_recomp.py, after changes
# to it or to stubs; otherwise the existing src/game/runtime/recomp_gen.c is kept)
cd "$(dirname "$0")/.."
# A running game keeps its exe locked against the link. Rather than killing every gt4pc on the machine
# (the user's open game, other test runs), move a running exe aside: Windows lets a running exe be
# renamed, and it keeps running from the new name. Copies left by earlier builds go once they exit.
for f in build/Release/gt4pc_running_*.exe; do [ -f "$f" ] && rm -f "$f" 2>/dev/null; done
if [ -f build/Release/gt4pc.exe ] && ! ( : >> build/Release/gt4pc.exe ) 2>/dev/null; then
  mv build/Release/gt4pc.exe "build/Release/gt4pc_running_$(date +%H%M%S).exe" && echo "  gt4pc.exe in use: moved aside, left running" >&2
fi
t() { local s=$(date +%s); "$@"; echo "  [$(( $(date +%s) - s )) s] $*" >&2; }
# import + compile only when their inputs changed since the last time they ran clean: the
# overrides, the port's headers, the import/build tools (the decomp checkout is pinned by
# decomp.lock; --full forces both). A runtime, recomp or hal change skips straight to the link.
STAMP=build/game/.import_stamp
RECOMP=; FULL=
for a in "$@"; do [ "$a" = "--recomp" ] && RECOMP=1; [ "$a" = "--full" ] && FULL=1; done
changed=1
if [ -z "$FULL" ] && [ -f "$STAMP" ]; then
  changed=$(find src/game tools -newer "$STAMP" -type f       ! -path "src/game/runtime/*" ! -name gen_recomp.py ! -name port_link.py ! -name rebuild.sh       ! -name "*.pyc" ! -path "tools/llvm/*" 2>/dev/null | head -1)
fi
if [ -n "$changed" ]; then
  touch "$STAMP.new"
  set -o pipefail  # a failed import or compile stops here and leaves the stamp alone, so the next run retries
  t py -3 tools/port_import.py 2>&1 | tail -3 | cut -c1-160 || { echo "port_import FAILED" >&2; rm -f "$STAMP.new"; exit 1; }
  t py -3 tools/port_build.py $([ -z "$FULL" ] && echo --pending) 2>&1 | tail -1 || { echo "port_build FAILED" >&2; rm -f "$STAMP.new"; exit 1; }
  set +o pipefail
  mv "$STAMP.new" "$STAMP"
else
  echo "  import + compile skipped (no override/header/tool change)" >&2
fi
[ -n "$RECOMP" ] && t py -3 tools/gen_recomp.py 2>&1 | tail -1 | cut -c1-60
py -3 tools/port_link.py > build/game/port_link.log 2>&1 || { echo "port_link FAILED:" >&2; tail -6 build/game/port_link.log >&2; exit 1; }
grep -E "objects [0-9]|rt_.*error| error:" build/game/port_link.log | head -5
# the exe: build64.cmd on the 64-bit line, build.cmd for the 32-bit one (GT4_ARCH=x86). The 32-bit
# script on a 64-bit tree failed its link every time, and on a fresh tree it set build/Release up as
# 32-bit, which build64.cmd then reused and could not link.
BUILD_CMD=build64.cmd; [ "${GT4_ARCH:-x64}" = "x86" ] && BUILD_CMD=build.cmd
for i in 1 2 3; do
  out=$(t cmd //c "$(cygpath -w "$PWD")\\$BUILD_CMD Release" 2>&1)
  if echo "$out" | grep -q "malformed archive"; then echo "archive glitch, retry"; continue; fi
  echo "$out" | grep -iE "error|\[[0-9]+ s\]" | head -8; break
done
