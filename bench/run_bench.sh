#!/usr/bin/env bash
# Builds Bezel, then benchmarks it. Pass --tauri to compare with stock Tauri 2.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
make -C "$ROOT" all
python3 "$ROOT/bench/bench_bezel.py" "$@"
