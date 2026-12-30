#!/usr/bin/env bash

BENCHMARK_BIN="${1:-./build/benchmark}"
ITERATIONS="${2:-100000}"
OUTPUT_DIR="${3:-benchmarks/results}"

mkdir -p "$OUTPUT_DIR"

if command -v perf &> /dev/null; then
    echo "Running benchmark with perf stats..."
    
    perf stat -e cache-references,cache-misses,L1-dcache-loads,L1-dcache-load-misses,LLC-loads,LLC-load-misses \
        "$BENCHMARK_BIN" "$ITERATIONS" > "$OUTPUT_DIR/benchmark.csv" 2> "$OUTPUT_DIR/perf_stats.txt"
    
    echo "Perf stats saved to $OUTPUT_DIR/perf_stats.txt"
else
    echo "perf not available, running benchmark without cache stats..."
    "$BENCHMARK_BIN" "$ITERATIONS" > "$OUTPUT_DIR/benchmark.csv"
fi

echo "Benchmark results saved to $OUTPUT_DIR/benchmark.csv"
