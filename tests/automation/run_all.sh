#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

echo "=== 1/4: C++ automation_core unit tests ==="
bash tests/automation/run_unit.sh

echo "=== 2/4: Python GT4AutoClient mock tests ==="
python3 tests/automation/test_gt4_auto.py -v

echo "=== 3/4: Linux build / host toolchain tests ==="
python3 tests/linux/test_linux_build.py

if [[ "${1:-}" == "--unit-only" ]]; then
    echo "=== Skipping E2E (--unit-only) ==="
    exit 0
fi

echo "=== 4/4: Live E2E automation tests (gt4pc.exe retail) ==="
python3 tests/automation/test_e2e_automation.py -v
