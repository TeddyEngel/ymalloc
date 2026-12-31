#include "unity/unity.h"

void run_size_class_tests(void);
void run_segment_tests(void);
void run_ym_slab_tests(void);
void run_heap_tests(void);
void run_ymalloc_tests(void);
void run_large_tests(void);
void run_slab_pool_tests(void);
void run_strategy_tests(void);
void run_cache_tests(void);
void run_os_tests(void);
void run_lock_tests(void);
void run_thread_tests(void);
void run_trace_tests(void);
void run_trace_file_tests(void);
void run_trace_generate_tests(void);
void run_replay_tests(void);
void run_optimize_tests(void);
void run_bench_statistics_tests(void);
void run_bench_random_tests(void);
void run_bench_allocator_tests(void);
void run_bench_limits_tests(void);
void run_bench_threads_tests(void);
void cache_setUp(void);
void ymalloc_setUp(void);

void setUp(void)
{
    cache_setUp();
    ymalloc_setUp();
}

void tearDown(void) {}

int main(void)
{
    UNITY_BEGIN();

	run_size_class_tests();
	run_segment_tests();
	run_ym_slab_tests();
	run_heap_tests();
	run_ymalloc_tests();
	run_large_tests();
	run_slab_pool_tests();
	run_strategy_tests();
	run_cache_tests();
	run_os_tests();
	run_lock_tests();
	run_thread_tests();
	run_trace_tests();
	run_trace_file_tests();
	run_trace_generate_tests();
	run_replay_tests();
	run_optimize_tests();
	run_bench_statistics_tests();
	run_bench_random_tests();
	run_bench_allocator_tests();
	run_bench_limits_tests();
	run_bench_threads_tests();

    return UNITY_END();
}
