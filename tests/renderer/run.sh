#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for test in tests/renderer/*.cpp; do
    "${CXX:-clang++}" -std=c++20 -msse4.1 -fms-extensions -Isrc -Wall -Wextra -Werror "$test" -o "$out/check"
    "$out/check"
done
