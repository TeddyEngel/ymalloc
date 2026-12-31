#include "bench_limits.h"

size_t ym_bench_effective_operations(size_t requested_operations, size_t object_size)
{
	if (object_size == 0)
		object_size = 1;

	size_t live_object_cap = YM_BENCH_MAXIMUM_LIVE_BYTES / object_size;
	if (live_object_cap < YM_BENCH_MINIMUM_EFFECTIVE_OPERATIONS)
		live_object_cap = YM_BENCH_MINIMUM_EFFECTIVE_OPERATIONS;

	return requested_operations < live_object_cap ? requested_operations : live_object_cap;
}