#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/v211"
(cd "$tmp/v211" && cmake -E tar xf "$root/src/v3/upstream.zip")
cmake -DV3_DIR="$tmp/v211" -P "$root/src/v3/repair.cmake"
"${CXX:-g++}" -std=c++20 -O2 -I"$tmp/v211" -DV3_REPLAY_211 "$root/tests/v3_replay.cpp" -o "$tmp/old"
"${CXX:-g++}" -std=c++20 -O2 -I"$root/src/v3" "$root/tests/v3_replay.cpp" -o "$tmp/new"
"$tmp/old" > "$tmp/old.csv"
"$tmp/new" > "$tmp/new.csv"
"$tmp/old" --seed-sweep > "$tmp/old-seeds.csv"
"$tmp/new" --seed-sweep > "$tmp/new-seeds.csv"
python3 - "$tmp/old.csv" "$tmp/new.csv" "$tmp/old-seeds.csv" "$tmp/new-seeds.csv" <<'PY'
import csv
import math
import statistics
import sys

def load(path):
    with open(path, newline="") as source:
        return {key: list(map(float, values)) for key, *values in csv.reader(source)}

old, new = map(load, sys.argv[1:3])
if old.keys() != new.keys():
    raise SystemExit("Replay scenarios differ")
for case, values in old.items():
    current = new[case]
    if not all(map(math.isfinite, values + current)):
        raise SystemExit(f"Non-finite metric in {case}")
    print(f"{case:<44} {values!s:>22} -> {current}")
    if case in {"reversal_sign_ms", "stop_to_10pct_ms", "velocity_rmse_px_s"}:
        if not 0 <= current[0] < values[0]:
            raise SystemExit(f"Transition or velocity regression in {case}")
    elif case.startswith(("ramp_", "mixed_", "random_")) or case == "stationary_lead_rms_px":
        if any(after > before + 0.1 for before, after in zip(values, current)):
            raise SystemExit(f"Tracking regression in {case}")

def seed_metrics(path):
    with open(path, newline="") as source:
        return {(int(seed), case): (float(mean), float(p95)) for seed, case, mean, p95 in csv.reader(source)}

old_seeds, new_seeds = map(seed_metrics, sys.argv[3:])
if len(old_seeds) != 192 or old_seeds.keys() != new_seeds.keys():
    raise SystemExit("Seeded replay coverage differs")
for case in sorted({case for _, case in old_seeds}):
    for index, metric in enumerate(("mean", "p95")):
        before = [old_seeds[seed, case][index] for seed in range(1, 65)]
        after = [new_seeds[seed, case][index] for seed in range(1, 65)]
        if not all(map(math.isfinite, before + after)) or statistics.mean(after) >= statistics.mean(before):
            raise SystemExit(f"Seeded aggregate regression in {case} {metric}")
        improved = sum(y < x for x, y in zip(before, after))
        print(f"{case} {metric}: {statistics.mean(before):.2f} -> {statistics.mean(after):.2f} px, {improved}/64 lower")
PY
