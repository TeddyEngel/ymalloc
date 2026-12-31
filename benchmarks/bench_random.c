#include "bench_random.h"

#define YM_BENCH_RANDOM_ZERO_SEED_REPLACEMENT 0x9E3779B97F4A7C15ULL
#define YM_BENCH_RANDOM_MULTIPLIER 2685821657736338717ULL

void ym_bench_random_seed(ym_bench_random_t* random, uint64_t seed)
{
	if (seed == 0)
		seed = YM_BENCH_RANDOM_ZERO_SEED_REPLACEMENT;
	random->state = seed;
}

uint64_t ym_bench_random_next(ym_bench_random_t* random)
{
	uint64_t state = random->state;
	state ^= state >> 12;
	state ^= state << 25;
	state ^= state >> 27;
	random->state = state;
	return state * YM_BENCH_RANDOM_MULTIPLIER;
}

size_t ym_bench_random_range(ym_bench_random_t* random, size_t minimum, size_t maximum)
{
	if (maximum <= minimum)
		return minimum;

	size_t span = maximum - minimum + 1;
	return minimum + (size_t)(ym_bench_random_next(random) % (uint64_t)span);
}

void ym_bench_random_shuffle(ym_bench_random_t* random, size_t* values, size_t count)
{
	for (size_t i = count; i > 1; i--)
	{
		size_t swap_index = (size_t)(ym_bench_random_next(random) % (uint64_t)i);
		size_t saved_value = values[i - 1];
		values[i - 1] = values[swap_index];
		values[swap_index] = saved_value;
	}
}