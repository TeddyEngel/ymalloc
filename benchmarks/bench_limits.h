#ifndef YM_BENCH_LIMITS_H
#define YM_BENCH_LIMITS_H

#include <stddef.h>

/* Budget on live object bytes for benchmark rows that keep every allocated
 * object live until the end of the repetition (row 1 alloc/free, row 2,
 * row 3). Keeps peak RSS bounded. */
#define YM_BENCH_MAXIMUM_LIVE_BYTES (64u * 1024u * 1024u)

/* Floor for the live-byte cap, so a huge object size still runs a useful
 * number of operations. */
#define YM_BENCH_MINIMUM_EFFECTIVE_OPERATIONS 1000u

/* Effective operation count for one (benchmark, size) row:
 * minimum(requested_operations,
 *         maximum(YM_BENCH_MINIMUM_EFFECTIVE_OPERATIONS,
 *                 YM_BENCH_MAXIMUM_LIVE_BYTES / object_size)).
 * object_size 0 is treated as 1. */
size_t ym_bench_effective_operations(size_t requested_operations, size_t object_size);

#endif /* YM_BENCH_LIMITS_H */