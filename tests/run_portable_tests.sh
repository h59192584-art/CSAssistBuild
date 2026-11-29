#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CXX="${CXX:-g++}"
OUT="${TMPDIR:-/tmp}/csassist-v132-tests"
mkdir -p "$OUT"
"$CXX" -std=c++20 -O2 -I"$ROOT/test_shims" -I"$ROOT" "$ROOT/tests/pid_udp_tests.cpp" -o "$OUT/pid_udp_tests"
"$OUT/pid_udp_tests"
"$CXX" -std=c++20 -O2 -I"$ROOT/test_shims" -I"$ROOT" "$ROOT/tests/crosshair_tracker_tests.cpp" -o "$OUT/crosshair_tracker_tests"
"$OUT/crosshair_tracker_tests"
"$CXX" -std=c++20 -O2 "$ROOT/tests/resource_governor_tests.cpp" -o "$OUT/resource_governor_tests"
"$OUT/resource_governor_tests"

if [[ "$(uname -m)" == "x86_64" ]]; then
 "$CXX" -std=c++20 -O2 -mavx2 -c "$ROOT/src/preprocess_avx2.cpp" -o "$OUT/preprocess_avx2.o"
 "$CXX" -std=c++20 -O2 "$ROOT/tests/preprocess_tests.cpp" "$ROOT/src/preprocess.cpp" "$OUT/preprocess_avx2.o" -o "$OUT/preprocess_tests"
 "$OUT/preprocess_tests"
fi

# Rebuild repaired upstream headers from a fresh extraction.
mkdir -p "$OUT/v3_upstream"
(cd "$OUT/v3_upstream" && cmake -E tar xf "$ROOT/src/v3/upstream.zip")
cmake -DV3_DIR="$OUT/v3_upstream" -P "$ROOT/src/v3/repair.cmake"
"$CXX" -std=c++20 -O2 -I"$ROOT/test_shims" -I"$OUT/v3_upstream" -DCSASSIST_V3_CONTROL "$ROOT/tests/v3_adapter_tests.cpp" -o "$OUT/v3_adapter_tests"
"$OUT/v3_adapter_tests"
"$CXX" -std=c++20 -O2 -I"$OUT/v3_upstream" "$ROOT/tests/v3_repair_tests.cpp" -o "$OUT/v3_repair_tests"
"$OUT/v3_repair_tests"

"$CXX" -std=c++20 -O2 -I"$OUT/v3_upstream" "$ROOT/tests/v3_clock_brake_tests.cpp" -o "$OUT/v3_clock_brake_tests"
"$OUT/v3_clock_brake_tests"
