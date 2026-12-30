#!/usr/bin/env bash

set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j --target ym_bench

mkdir -p benchmarks/results
output="benchmarks/results/$(date +%Y%m%d-%H%M%S).csv"
./build/ym_bench "$@" > "$output"
echo "$output"