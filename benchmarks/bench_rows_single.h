#ifndef YM_BENCH_ROWS_SINGLE_H
#define YM_BENCH_ROWS_SINGLE_H

#include "bench_rows_threads.h"

/* Row 8 "realloc_growth": single-threaded realloc growth patterns, reported
 * as "realloc_string" (grow by 1.5x per step to 1 MiB) and "realloc_vector"
 * (grow by 16 bytes per step to 65536). One CSV line per pattern and
 * allocator. */
void ym_bench_run_realloc_growth_rows(const ym_bench_threads_row_options_t* options);

/* Row 9 "large": single-threaded allocate, write first and last byte, free
 * of 1 to 256 MiB objects. One CSV line per size and allocator. */
void ym_bench_run_large_rows(const ym_bench_threads_row_options_t* options);

#endif /* YM_BENCH_ROWS_SINGLE_H */