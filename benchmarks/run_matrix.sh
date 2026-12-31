#!/usr/bin/env bash
#
# run_matrix.sh - runs the full benchmark matrix (PLAN.md section 7) and
# writes benchmarks/results/matrix-<date>.csv and
# benchmarks/results/matrix-<date>.md.
#
# Usage: ./benchmarks/run_matrix.sh [repetitions]   (default: 11)
#
# Env: MATRIX_SMOKE=1  smoke mode: ym_bench runs with --operations=20000,
#      traces are generated with --operations=100000 and row 10 is skipped.
#
# Rows 1-9:  one `ym_bench --repetitions=R` run covering every built-in
#            benchmark; its CSV is the timing section of the report.
# Row 10:    `benchmarks/run_external.sh <min(R,5)>` when
#            benchmarks/external/mimalloc-bench exists.
# Row 11:    `ym_replay <trace> --allocator=all --repetitions=R` for the
#            uniform, bimodal, webserver and producer_consumer traces,
#            generated with --operations=1000000 --seed=1 into
#            benchmarks/results/traces/ (git-ignored) unless already present.
# Row 12:    RSS matrix. For every benchmark name of rows 4 to 9 and every
#            allocator (system, ymalloc), and for every replay trace, the
#            tool runs as its own process under /usr/bin/time (-l on macOS,
#            -v on Linux) with --steady-rss:
#              peak   = maximum resident set size reported by /usr/bin/time,
#                       converted to kB (macOS reports bytes, Linux kB)
#              steady = the steady_rss_kb=<n> line the tool prints on stderr
#            Row-12 CSV lines reuse two columns of rows 1-11 with a different
#            meaning: the median column (8) holds the PEAK rss in kB and the
#            p95 column (9) holds the STEADY rss in kB; column 12 repeats the
#            peak. Format:
#            12,<benchmark>,<allocator>,0,0,3,1,<peak kb>,<steady kb>,0,0,<peak kb>
set -euo pipefail

REPETITIONS="${1:-11}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
RESULTS_DIR="${ROOT_DIR}/benchmarks/results"
TRACES_DIR="${RESULTS_DIR}/traces"
DATE="$(date +%Y-%m-%d)"
CSV="${RESULTS_DIR}/matrix-${DATE}.csv"
MARKDOWN="${RESULTS_DIR}/matrix-${DATE}.md"
OS_NAME="$(uname -s)"

BENCH_EXTRA_ARGS=()
TRACE_OPERATIONS=1000000
SKIP_EXTERNAL=0
if [ "${MATRIX_SMOKE:-0}" = "1" ]; then
	BENCH_EXTRA_ARGS=(--operations=20000)
	TRACE_OPERATIONS=100000
	SKIP_EXTERNAL=1
fi

TRACE_NAMES=(uniform bimodal webserver producer_consumer)
RSS_BENCHMARKS=(thread_scaling producer_consumer larson cache_thrash cache_scratch realloc_string realloc_vector large)
RSS_ALLOCATORS=(system ymalloc)

for tool in ym_bench ym_tracegen ym_replay; do
	if [ ! -x "${BUILD_DIR}/${tool}" ]; then
		echo "run_matrix.sh: error: ${BUILD_DIR}/${tool} is not built; run ./build.sh first" >&2
		exit 1
	fi
done

mkdir -p "${RESULTS_DIR}" "${TRACES_DIR}"

if [ "$OS_NAME" = "Darwin" ]; then
	LOAD_AVERAGE="$(sysctl -n vm.loadavg)"
	MACHINE_BRAND="$(sysctl -n machdep.cpu.brand_string)"
	MACHINE_CORES="$(sysctl -n hw.ncpu)"
	MACHINE_RAM_GB="$(( $(sysctl -n hw.memsize) / 1073741824 ))"
	OS_VERSION="macOS $(sw_vers -productVersion)"
else
	LOAD_AVERAGE="$(cut -d' ' -f1-3 /proc/loadavg)"
	MACHINE_BRAND="$(awk -F': ' '/model name/ {print $2; exit}' /proc/cpuinfo)"
	MACHINE_CORES="$(nproc)"
	MACHINE_RAM_GB="$(awk '/MemTotal/ {printf "%d", $2 / 1048576}' /proc/meminfo)"
	OS_VERSION="$(uname -sr)"
fi

# Peak RSS in kB from a /usr/bin/time report file.
peak_rss_kb() { # <time output file>
	if [ "$OS_NAME" = "Darwin" ]; then
		awk '/maximum resident set size/ { printf "%d", $1 / 1024; exit }' "$1"
	else
		awk -F': ' '/Maximum resident set size/ { print $2; exit }' "$1"
	fi
}

# The steady_rss_kb=<n> line the benchmarked tool printed on stderr.
steady_rss_kb() { # <time output file>
	awk -F= '/steady_rss_kb=/ { print $2; exit }' "$1"
}

# Runs the given command as its own process under /usr/bin/time; the command's
# stdout is dropped, its stderr and the time report land in the output file.
run_timed() { # <time output file> <command...>
	local time_output_file="$1"
	shift
	if [ "$OS_NAME" = "Darwin" ]; then
		/usr/bin/time -l "$@" > /dev/null 2> "$time_output_file"
	else
		/usr/bin/time -v "$@" > /dev/null 2> "$time_output_file"
	fi
}

echo "run_matrix.sh: rows 1-9 (ym_bench, ${REPETITIONS} repetitions)" >&2

BENCH_CSV="$(mktemp)"
"${BUILD_DIR}/ym_bench" --repetitions="${REPETITIONS}" \
	${BENCH_EXTRA_ARGS[@]+"${BENCH_EXTRA_ARGS[@]}"} > "${BENCH_CSV}"

EXTERNAL_CSV="$(mktemp)"
: > "${EXTERNAL_CSV}"
if [ "$SKIP_EXTERNAL" -eq 0 ] && [ -e "${ROOT_DIR}/benchmarks/external/mimalloc-bench" ]; then
	EXTERNAL_REPETITIONS="${REPETITIONS}"
	if [ "${EXTERNAL_REPETITIONS}" -gt 5 ]; then
		EXTERNAL_REPETITIONS=5
	fi
	echo "run_matrix.sh: row 10 (run_external.sh, ${EXTERNAL_REPETITIONS} repetitions)" >&2
	bash "${ROOT_DIR}/benchmarks/run_external.sh" "${EXTERNAL_REPETITIONS}" > "${EXTERNAL_CSV}"
fi

REPLAY_CSV="$(mktemp)"
: > "${REPLAY_CSV}"
first_replay=1
for trace_name in "${TRACE_NAMES[@]}"; do
	trace_file="${TRACES_DIR}/${trace_name}.trace"
	if [ ! -f "${trace_file}" ]; then
		echo "run_matrix.sh: generating trace ${trace_name} (${TRACE_OPERATIONS} operations)" >&2
		"${BUILD_DIR}/ym_tracegen" "${trace_name}" "${trace_file}" \
			--operations="${TRACE_OPERATIONS}" --seed=1
	fi
	replay_run_csv="$(mktemp)"
	"${BUILD_DIR}/ym_replay" "${trace_file}" --allocator=all \
		--repetitions="${REPETITIONS}" > "${replay_run_csv}"
	# ym_replay prints a CSV header per run; keep only the first one.
	if [ "$first_replay" -eq 1 ]; then
		cat "${replay_run_csv}" >> "${REPLAY_CSV}"
		first_replay=0
	else
		tail -n +2 "${replay_run_csv}" >> "${REPLAY_CSV}"
	fi
	rm -f "${replay_run_csv}"
done

# One header, then the bodies of rows 1-11 in matrix order.
: > "${CSV}"
head -n 1 "${BENCH_CSV}" >> "${CSV}"
tail -n +2 "${BENCH_CSV}" >> "${CSV}"
if [ -s "${EXTERNAL_CSV}" ]; then
	tail -n +2 "${EXTERNAL_CSV}" >> "${CSV}"
fi
tail -n +2 "${REPLAY_CSV}" >> "${CSV}"

# Speedup table for rows 1-11, before row 12 is appended (its columns mean
# something else; see the header comment).
COMPARE_OUTPUT="$(python3 "${ROOT_DIR}/benchmarks/compare.py" --versus=system "${CSV}")"

echo "run_matrix.sh: row 12 (RSS, 3 repetitions per process)" >&2

RSS_CSV="$(mktemp)"
: > "${RSS_CSV}"

for benchmark_name in "${RSS_BENCHMARKS[@]}"; do
	for allocator in "${RSS_ALLOCATORS[@]}"; do
		time_output_file="$(mktemp)"
		run_timed "${time_output_file}" "${BUILD_DIR}/ym_bench" \
			--repetitions=3 --allocator="${allocator}" \
			--filter="${benchmark_name}" --steady-rss \
			${BENCH_EXTRA_ARGS[@]+"${BENCH_EXTRA_ARGS[@]}"}
		peak="$(peak_rss_kb "${time_output_file}")"
		steady="$(steady_rss_kb "${time_output_file}")"
		[ -n "${peak}" ] || peak=0
		[ -n "${steady}" ] || steady=0
		printf '12,%s,%s,0,0,3,1,%s,%s,0,0,%s\n' \
			"${benchmark_name}" "${allocator}" "${peak}" "${steady}" "${peak}" >> "${RSS_CSV}"
		rm -f "${time_output_file}"
	done
done

for trace_name in "${TRACE_NAMES[@]}"; do
	for allocator in "${RSS_ALLOCATORS[@]}"; do
		time_output_file="$(mktemp)"
		run_timed "${time_output_file}" "${BUILD_DIR}/ym_replay" \
			"${TRACES_DIR}/${trace_name}.trace" --allocator="${allocator}" \
			--repetitions=3 --steady-rss
		peak="$(peak_rss_kb "${time_output_file}")"
		steady="$(steady_rss_kb "${time_output_file}")"
		[ -n "${peak}" ] || peak=0
		[ -n "${steady}" ] || steady=0
		printf '12,replay_%s,%s,0,0,3,1,%s,%s,0,0,%s\n' \
			"${trace_name}" "${allocator}" "${peak}" "${steady}" "${peak}" >> "${RSS_CSV}"
		rm -f "${time_output_file}"
	done
done

cat "${RSS_CSV}" >> "${CSV}"

RSS_TABLE="$(awk -F, '
$1 == 12 {
	name = $2
	allocator = $3
	if (!(name in seen)) { seen[name] = 1; order[++count] = name }
	if (allocator == "system") { system_peak[name] = $8; system_steady[name] = $9 }
	else if (allocator == "ymalloc") { ymalloc_peak[name] = $8; ymalloc_steady[name] = $9 }
}
END {
	print "| benchmark | peak system (kB) | steady system (kB) | peak ymalloc (kB) | steady ymalloc (kB) | peak ratio | steady ratio |"
	print "|---|---:|---:|---:|---:|---:|---:|"
	for (i = 1; i <= count; i++) {
		name = order[i]
		peak_ratio = (system_peak[name] + 0 > 0) ? sprintf("%.3f", ymalloc_peak[name] / system_peak[name]) : "n/a"
		steady_ratio = (system_steady[name] + 0 > 0) ? sprintf("%.3f", ymalloc_steady[name] / system_steady[name]) : "n/a"
		printf "| %s | %s | %s | %s | %s | %s | %s |\n", name, system_peak[name], system_steady[name], ymalloc_peak[name], ymalloc_steady[name], peak_ratio, steady_ratio
	}
}' "${RSS_CSV}")"

{
	echo "# Benchmark matrix ${DATE}"
	echo
	echo "- Date: ${DATE}"
	echo "- Machine: ${MACHINE_BRAND} (${MACHINE_CORES} cores, ${MACHINE_RAM_GB} GB RAM)"
	echo "- OS: ${OS_VERSION}"
	echo "- Load average at start: ${LOAD_AVERAGE}"
	echo "- Repetitions: ${REPETITIONS}"
	if [ "${MATRIX_SMOKE:-0}" = "1" ]; then
		echo "- Smoke mode: yes (ym_bench --operations=20000, traces --operations=${TRACE_OPERATIONS}, row 10 skipped)"
	fi
	echo
	echo "## Speedups against the system allocator (rows 1-11, median ns per op)"
	echo
	echo '```'
	echo "${COMPARE_OUTPUT}"
	echo '```'
	echo
	echo "## Row 12: peak and steady RSS"
	echo
	echo "In the row-12 CSV lines the median column holds the peak rss in kB and the p95 column the steady rss in kB (see the comment at the top of run_matrix.sh)."
	echo
	echo "${RSS_TABLE}"
} > "${MARKDOWN}"

rm -f "${BENCH_CSV}" "${EXTERNAL_CSV}" "${REPLAY_CSV}" "${RSS_CSV}"

echo "run_matrix.sh: wrote ${CSV} and ${MARKDOWN}" >&2