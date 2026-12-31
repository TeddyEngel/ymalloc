#ifndef YM_BENCH_ROWS_THREADS_H
#define YM_BENCH_ROWS_THREADS_H

#include <stddef.h>

/* Options the multi-threaded rows need from the harness. filter follows the
 * same substring rule as the single-threaded rows: NULL runs everything. */
typedef struct ym_bench_threads_row_options_s
{
	const char* filter;
	const char* allocator_name; /* "all" or one registered name */
	size_t repetitions;
	size_t operations; /* per thread */
} ym_bench_threads_row_options_t;

/* Row 4 "thread_scaling": thread-local allocate/free mixes at 1, 2, 4, 8,
 * 10, 16 and 30 threads. One CSV line per thread count and allocator. */
void ym_bench_run_thread_scaling_rows(const ym_bench_threads_row_options_t* options);

/* Row 5 "producer_consumer": P producer/consumer pairs, 2P threads total.
 * One CSV line per pair count and allocator. */
void ym_bench_run_producer_consumer_rows(const ym_bench_threads_row_options_t* options);

#endif /* YM_BENCH_ROWS_THREADS_H */