#!/usr/bin/env bash
#
# run_external.sh - runs the mimalloc-bench subset (PLAN.md section 7,
# row 10) against the system allocator and against ymalloc, and prints CSV
# rows in the ym_bench format.
#
# Usage: ./benchmarks/run_external.sh [repetitions]   (default: 5)
#
# The benchmarks must be built first:
#   ./benchmarks/fetch_external.sh
#   cmake -B build && cmake --build build
#
# Scoring follows mimalloc-bench's bench.sh: xmalloc-test uses its printed
# rtime, rptest 2000000/memory-ops, glibc-thread 1e9/iterations; mstress and
# glibc-simple use wall seconds. Wall seconds and max RSS come from
# /usr/bin/time (-l on macOS, -v on Linux). Iteration counts are scaled down
# for mstress and rptest so a single run stays under roughly 10 seconds.
set -euo pipefail

REPETITIONS="${1:-5}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
OS_NAME="$(uname -s)"

if [ ! -d "${ROOT_DIR}/benchmarks/external/mimalloc-bench/bench" ]; then
	"${SCRIPT_DIR}/fetch_external.sh"
fi

if [ "$OS_NAME" = "Darwin" ]; then
	CORES="$(sysctl -n hw.perflevel0.physicalcpu 2>/dev/null || sysctl -n hw.physicalcpu)"
else
	CORES="$(nproc)"
fi

PROGRAMS="xmalloc-test mstress rptest glibc-simple glibc-thread"
ALLOCATORS="system ymalloc"

# The arguments mimalloc-bench's bench.sh uses for each program, with the
# iteration-like arguments (mstress ITER, rptest loops) divided by the scale
# factor so a single run stays short. Sets PROGRAM_ARGUMENTS and
# PROGRAM_THREADS.
program_arguments() { # <program> <scale>
	local scale="$2"
	case "$1" in
	xmalloc-test)
		PROGRAM_ARGUMENTS=(-w "$CORES" -t 5 -s 64)
		PROGRAM_THREADS="$CORES"
		;;
	mstress)
		PROGRAM_ARGUMENTS=("$CORES" 50 "$(( (25 + scale - 1) / scale ))")
		PROGRAM_THREADS="$CORES"
		;;
	rptest)
		PROGRAM_ARGUMENTS=("$CORES" 0 1 2 "$(( (500 + scale - 1) / scale ))" 1000 100 8 16000)
		PROGRAM_THREADS="$CORES"
		;;
	glibc-simple)
		PROGRAM_ARGUMENTS=()
		PROGRAM_THREADS=1
		;;
	glibc-thread)
		PROGRAM_ARGUMENTS=("$CORES")
		PROGRAM_THREADS="$CORES"
		;;
	*)
		echo "run_external.sh: error: unknown program $1" >&2
		exit 1
		;;
	esac
}

# One measured run of the program in PROGRAM_ARGUMENTS; the program's stdout
# goes to the given file. Prints "<wall seconds> <max rss kilobytes>" on
# stdout.
measure_run() { # <binary> <output file>
	local binary="$1" output_file="$2"
	local time_output status=0 wall rss_bytes rss_kb elapsed
	if [ "$OS_NAME" = "Darwin" ]; then
		time_output="$(/usr/bin/time -l "$binary" ${PROGRAM_ARGUMENTS[@]+"${PROGRAM_ARGUMENTS[@]}"} 2>&1 >"$output_file")" || status=$?
		if [ "$status" -ne 0 ]; then
			echo "run_external.sh: error: $binary exited with status $status" >&2
			exit 1
		fi
		wall="$(printf '%s\n' "$time_output" | awk '$2 == "real" && $1 ~ /^[0-9.]+$/ {print $1; exit}')"
		rss_bytes="$(printf '%s\n' "$time_output" | awk '/maximum resident set size/ {print $1; exit}')"
		printf '%s %d\n' "$wall" "$((rss_bytes / 1024))"
	else
		time_output="$(/usr/bin/time -v "$binary" ${PROGRAM_ARGUMENTS[@]+"${PROGRAM_ARGUMENTS[@]}"} 2>&1 >"$output_file")" || status=$?
		if [ "$status" -ne 0 ]; then
			echo "run_external.sh: error: $binary exited with status $status" >&2
			exit 1
		fi
		elapsed="$(printf '%s\n' "$time_output" | awk -F': ' '/Elapsed \(wall clock\)/ {print $2; exit}')"
		wall="$(printf '%s\n' "$elapsed" | awk -F: '{if (NF == 3) print $1 * 3600 + $2 * 60 + $3; else if (NF == 2) print $1 * 60 + $2; else print $1}')"
		rss_kb="$(printf '%s\n' "$time_output" | awk -F': ' '/Maximum resident set size/ {print $2; exit}')"
		printf '%s %s\n' "$wall" "$rss_kb"
	fi
}

# Runs the program once with unscaled arguments and prints the scale factor
# that keeps a single run under roughly 10 seconds.
calibrate_scale() { # <program> <allocator> <output file>
	local binary="${BUILD_DIR}/$1_$2"
	local wall scale
	program_arguments "$1" 1
	wall="$(measure_run "$binary" "$3" | cut -d' ' -f1)"
	scale="$(awk -v wall="$wall" 'BEGIN { s = int(wall / 10); if (wall > s * 10) s++; print (s < 1) ? 1 : s }')"
	printf '%s' "$scale"
}

echo "row,benchmark,allocator,size,threads,repetitions,operations,median_ns_per_op,p95_ns_per_op,minimum_ns_per_op,median_ops_per_sec,peak_rss_kb"

for program in $PROGRAMS; do
	for allocator in $ALLOCATORS; do
		binary="${BUILD_DIR}/${program}_${allocator}"
		if [ ! -x "$binary" ]; then
			echo "run_external.sh: error: $binary is not built; run cmake --build build first" >&2
			exit 1
		fi

		# rptest drops benchmark-*.txt in the current directory; run from a temp dir.
		run_directory="$(mktemp -d)"
		pushd "$run_directory" > /dev/null
		output_file="${run_directory}/output.txt"

		# xmalloc-test is time-bounded (-t 5 as in bench.sh); no scaling needed.
		if [ "$program" = "xmalloc-test" ]; then
			scale=1
		else
			scale="$(calibrate_scale "$program" "$allocator" "$output_file")"
		fi
		program_arguments "$program" "$scale"

		samples="$(mktemp)"
		for ((run_index = 0; run_index < REPETITIONS; run_index++)); do
			wall_rss="$(measure_run "$binary" "$output_file")"
			rss_kb="$(printf '%s' "$wall_rss" | cut -d' ' -f2)"
			case "$program" in
			xmalloc-test)
				score="$(sed -n 's/rtime: \([0-9.]*\).*/\1/p' "$output_file" | head -1)"
				;;
			rptest)
				memory_ops="$(sed -n 's/.*\.\.\.\([0-9]*\) memory ops.*/\1/p' "$output_file" | head -1)"
				score="$(awk -v ops="$memory_ops" 'BEGIN {printf "%.9f", 2000000 / ops}')"
				;;
			glibc-thread)
				iterations="$(sed -n 's/^\([0-9][0-9.]*\).*/\1/p' "$output_file" | head -1)"
				score="$(awk -v iterations="$iterations" 'BEGIN {printf "%.9f", 1000000000 / iterations}')"
				;;
			*)
				score="$(printf '%s' "$wall_rss" | cut -d' ' -f1)"
				;;
			esac
			if [ -z "$score" ]; then
				echo "run_external.sh: error: could not score the output of $program" >&2
				exit 1
			fi
			printf '%s %s\n' "$score" "$rss_kb" >> "$samples"
		done

		popd > /dev/null
		rm -rf "$run_directory"

		summary="$(python3 -c '
import math
import sys

walls = []
rss_values = []
for line in sys.stdin:
    parts = line.split()
    if len(parts) == 2:
        walls.append(float(parts[0]))
        rss_values.append(int(parts[1]))

def percentile_rank(sorted_values, fraction):
    rank = math.ceil(fraction * len(sorted_values))
    return sorted_values[max(rank - 1, 0)]

walls.sort()
rss_values.sort()
median_wall = percentile_rank(walls, 0.5)
print("%.2f %.2f %.2f %.0f %d" % (
    median_wall * 1e9,
    percentile_rank(walls, 0.95) * 1e9,
    walls[0] * 1e9,
    1e9 / median_wall,
    percentile_rank(rss_values, 0.5)))
' < "$samples")"
		rm -f "$samples"

		read -r median_ns p95_ns minimum_ns operations_per_second median_rss_kb <<EOF
$summary
EOF
		printf '10,%s,%s,0,%d,%d,1,%s,%s,%s,%s,%d\n' \
			"$program" "$allocator" "$PROGRAM_THREADS" "$REPETITIONS" \
			"$median_ns" "$p95_ns" "$minimum_ns" "$operations_per_second" "$median_rss_kb"
	done
done