#!/usr/bin/env bash

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
OUTPUT_DIR="$SCRIPT_DIR/results"
ITERATIONS="${1:-100000}"

echo "=== Slab Allocator Benchmark Suite ==="
echo "Iterations: $ITERATIONS"
echo ""

cd "$PROJECT_DIR"

echo "Building benchmark..."
cmake -B build -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build build --target benchmark > /dev/null
echo "Build complete."
echo ""

mkdir -p "$OUTPUT_DIR"

echo "Running benchmark..."
if command -v perf &> /dev/null; then
    echo "(with perf cache statistics)"
    perf stat -e cache-references,cache-misses,L1-dcache-loads,L1-dcache-load-misses \
        ./build/benchmark "$ITERATIONS" > "$OUTPUT_DIR/benchmark.csv" 2> "$OUTPUT_DIR/perf_stats.txt"
else
    echo "(perf not available - skipping cache statistics)"
    ./build/benchmark "$ITERATIONS" > "$OUTPUT_DIR/benchmark.csv"
fi
echo "Benchmark complete."
echo ""

echo "Generating graphs..."
if command -v gnuplot &> /dev/null; then
    gnuplot -e "datafile='$OUTPUT_DIR/benchmark.csv'; outdir='$OUTPUT_DIR'" "$SCRIPT_DIR/plot_results.gp"
    echo "Graphs generated:"
    ls -1 "$OUTPUT_DIR"/*.svg 2>/dev/null | while read f; do echo "  - $(basename "$f")"; done
else
    echo "WARNING: gnuplot not found. Install gnuplot to generate graphs."
    echo "  macOS: brew install gnuplot"
    echo "  Linux: apt install gnuplot"
fi
echo ""

echo "Generating markdown report..."
"$SCRIPT_DIR/generate_report.sh" "$OUTPUT_DIR"
echo ""

echo "=== Done ==="
echo "Results: $OUTPUT_DIR/"
echo "Report:  $OUTPUT_DIR/BENCHMARK.md"
