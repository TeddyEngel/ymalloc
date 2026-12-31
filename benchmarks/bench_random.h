#ifndef YM_BENCH_RANDOM_H
#define YM_BENCH_RANDOM_H

#include <stddef.h>
#include <stdint.h>

typedef struct ym_bench_random_s
{
	uint64_t state;
} ym_bench_random_t;

/* Seeds the generator. Seed 0 is replaced by 0x9E3779B97F4A7C15 because
 * xorshift64* is stuck at state 0 and would otherwise output only zeros. */
void ym_bench_random_seed(ym_bench_random_t* random, uint64_t seed);

/* Next xorshift64* output value. */
uint64_t ym_bench_random_next(ym_bench_random_t* random);

/* Uniform draw in [minimum, maximum], both ends inclusive. Returns minimum
 * when maximum <= minimum. */
size_t ym_bench_random_range(ym_bench_random_t* random, size_t minimum, size_t maximum);

/* Fisher-Yates shuffle of values[0 .. count - 1] in place. */
void ym_bench_random_shuffle(ym_bench_random_t* random, size_t* values, size_t count);

#endif /* YM_BENCH_RANDOM_H */