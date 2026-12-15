#!/usr/bin/env bash
# Build and run tests/lowram/test_low_ram.cpp: src/specii/rt/interp.c as recomp_full.py compiles it and
# src/hal/dmac.cpp in one 32-bit Windows program, at the port's base address. Under Linux it needs the cross
# toolchain's include and library flags in $GT4_TEST_FLAGS, and $GT4_TEST_RUN (wine) runs it; empty: build only.
# Nothing is written into the repo: the executable goes to $OUT (default $TEMP/gt4_lowram).
set -eu
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CLANG="${GT4_CLANG:-$ROOT/tools/llvm/bin/clang.exe}"
OUT="${OUT:-${TEMP:-/tmp}/gt4_lowram}"
mkdir -p "$OUT"
T="--target=i686-pc-windows-msvc -msse2 -mfpmath=sse -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-math-errno"
for f in "$ROOT/src/specii/rt/interp.c" "$ROOT/src/specii/ee_fpu.c" "$ROOT/tests/lowram/test_tables.c"; do
  "$CLANG" $T -O1 -w -I"$ROOT/src/specii" ${GT4_TEST_FLAGS:-} -c "$f" -o "$OUT/$(basename "$f").o"
done
"$CLANG" $T -O2 -std=c++20 -DGT4_SPECII=1 -DNOMINMAX -DWIN32_LEAN_AND_MEAN -D_CRT_SECURE_NO_WARNINGS -I"$ROOT/src" ${GT4_TEST_FLAGS:-} \
  "$ROOT/tests/lowram/test_low_ram.cpp" "$OUT"/*.o -o "$OUT/test_low_ram.exe" -fuse-ld=lld \
  -Wl,/base:0x60000000,/fixed,/dynamicbase:no,/largeaddressaware,/safeseh:no
[ -n "${GT4_TEST_RUN-run}" ] || exit 0
if [ "${GT4_TEST_RUN-run}" = run ]; then "$OUT/test_low_ram.exe"; else $GT4_TEST_RUN "$OUT/test_low_ram.exe"; fi
