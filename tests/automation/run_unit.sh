#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd -P)
OUT=${OUT:-/tmp/gt4_auto_unit}
mkdir -p "$OUT"
CXX=${CXX:-$(command -v clang++ || command -v g++ || true)}
if [ -n "$CXX" ]; then
    "$CXX" -std=c++20 -O2 -Wall -Wextra -Werror "$ROOT/tests/automation/test_automation_unit.cpp" -o "$OUT/test_automation_unit"
    "$OUT/test_automation_unit"
else
    podman run --rm --security-opt label=disable -v "$ROOT:$ROOT:ro" -v "$OUT:$OUT" -w "$ROOT" gt4regpu-build \
        bash -c "clang++ -std=c++20 -O2 -Wall -Wextra -Werror tests/automation/test_automation_unit.cpp -o '$OUT/test_automation_unit' && '$OUT/test_automation_unit'"
fi
