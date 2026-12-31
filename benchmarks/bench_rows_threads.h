#ifndef YM_BENCH_ROWS_THREADS_H
#define YM_BENCH_ROWS_THREADS_H

#include <stddef.h>

#include "bench_allocator.h"

/* Options the multi-threaded rows need from the harness. filter follows the
 * same substring rule as the single-threaded rows: NULL runs everything. */
typedef struct ym_bench_threads_row_options_s
{
	const char* filter;
	const char* allocator_name; /* "all" or one registered name */
	size_t repetitions;
	size_t operations; /* per thread */
} ym_bench_threads_row_options_t;

/* 1 when the benchmark name passes the filter (NULL filter runs everything). */
int ym_bench_rows_selected(const ym_bench_threads_row_options_t* options,
	const char* benchmark);

/* Fills allocators with the selected allocators and returns how many. */
size_t ym_bench_rows_select_allocators(const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t maximum_count);

/* One CSV line per participant from the samples array, same format as
 * ym_bench_run_and_report in ym_bench.c. */
void ym_bench_rows_print_line(int row, const char* benchmark,
	const char* allocator_name, size_t size, int thread_count,
	size_t repetitions, size_t operations, double* samples);

/* Row 4 "thread_scaling": thread-local allocate/free mixes at 1, 2, 4, 8,
 * 10, 16 and 30 threads. One CSV line per thread count and allocator. */
void ym_bench_run_thread_scaling_rows(const ym_bench_threads_row_options_t* options);

/* Row 5 "producer_consumer": P producer/consumer pairs, 2P threads total.
 * One CSV line per pair count and allocator. */
void ym_bench_run_producer_consumer_rows(const ym_bench_threads_row_options_t* options);

/* Row 6 "larson": larson-style server simulation, T threads freeing objects
 * of shifted thread arrays in 10 rounds. One CSV line per thread count and
 * allocator. */
void ym_bench_run_larson_rows(const ym_bench_threads_row_options_t* options);

/* Row 7a "cache_thrash": T threads hammering one 8-byte object each. One CSV
 * line per thread count and allocator. */
void ym_bench_run_cache_thrash_rows(const ym_bench_threads_row_options_t* options);

/* Row 7b "cache_scratch": T threads freeing adjacent 8-byte objects, then
 * allocate/write/free cycles. One CSV line per thread count and allocator. */
void ym_bench_run_cache_scratch_rows(const ym_bench_threads_row_options_t* options);

#endif /* YM_BENCH_ROWS_THREADS_H */