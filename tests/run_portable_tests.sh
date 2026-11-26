#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CXX="${CXX:-g++}"
OUT="${TMPDIR:-/tmp}/csassist-v129-tests"
mkdir -p "$OUT"
"$CXX" -std=c++20 -O2 -I"$ROOT/test_shims" -I"$ROOT" "$ROOT/tests/pid_udp_tests.cpp" -o "$OUT/pid_udp_tests"
"$OUT/pid_udp_tests"
"$CXX" -std=c++20 -O2 -I"$ROOT/test_shims" -I"$ROOT" "$ROOT/tests/crosshair_tracker_tests.cpp" -o "$OUT/crosshair_tracker_tests"
"$OUT/crosshair_tracker_tests"
"$CXX" -std=c++20 -O2 "$ROOT/tests/resource_governor_tests.cpp" -o "$OUT/resource_governor_tests"
"$OUT/resource_governor_tests"
