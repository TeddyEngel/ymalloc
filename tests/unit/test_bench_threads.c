#include "unity/unity.h"

#include "bench_threads.h"

#include <stdint.h>

#define SPSC_RING_TEST_CAPACITY 8
#define SPSC_RING_FULL_TEST_CAPACITY 4
#define RUN_THREADS_TEST_THREAD_COUNT 4

typedef struct run_threads_test_argument_s
{
	uint64_t thread_index;
	uint64_t result;
} run_threads_test_argument_t;

static void* run_threads_test_main(void* argument)
{
	run_threads_test_argument_t* test_argument = argument;
	test_argument->result = test_argument->thread_index + 1;
	return NULL;
}

void test_SpscRing_PushPop_PreservesOrder(void)
{
	ym_bench_spsc_ring_t ring;

	/* Arrange */
	TEST_ASSERT_EQUAL_INT(0, ym_bench_spsc_ring_initialize(&ring, SPSC_RING_TEST_CAPACITY));

	for (size_t push_index = 0; push_index < SPSC_RING_TEST_CAPACITY; push_index++)
	{
		/* Act */
		int pushed = ym_bench_spsc_ring_push(&ring, (void*)(uintptr_t)(push_index + 1));

		/* Assert */
		TEST_ASSERT_EQUAL_INT(1, pushed);
	}

	for (size_t pop_index = 0; pop_index < SPSC_RING_TEST_CAPACITY; pop_index++)
	{
		/* Act */
		void* pointer = ym_bench_spsc_ring_pop(&ring);

		/* Assert */
		TEST_ASSERT_EQUAL_UINT((uintptr_t)(pop_index + 1), (uintptr_t)pointer);
	}

	/* Act */
	ym_bench_spsc_ring_destroy(&ring);
}

void test_SpscRing_Full_PushReturnsZero(void)
{
	ym_bench_spsc_ring_t ring;

	/* Arrange */
	TEST_ASSERT_EQUAL_INT(0,
		ym_bench_spsc_ring_initialize(&ring, SPSC_RING_FULL_TEST_CAPACITY));

	for (size_t push_index = 0; push_index < SPSC_RING_FULL_TEST_CAPACITY; push_index++)
	{
		/* Act */
		int pushed = ym_bench_spsc_ring_push(&ring, (void*)(uintptr_t)(push_index + 1));

		/* Assert */
		TEST_ASSERT_EQUAL_INT(1, pushed);
	}

	/* Act */
	int pushed_when_full = ym_bench_spsc_ring_push(&ring, (void*)(uintptr_t)99);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(0, pushed_when_full);

	/* Act */
	void* pointer = ym_bench_spsc_ring_pop(&ring);

	/* Assert */
	TEST_ASSERT_EQUAL_UINT(1, (uintptr_t)pointer);

	ym_bench_spsc_ring_destroy(&ring);
}

void test_SpscRing_Empty_PopReturnsNull(void)
{
	ym_bench_spsc_ring_t ring;

	/* Arrange */
	TEST_ASSERT_EQUAL_INT(0, ym_bench_spsc_ring_initialize(&ring, SPSC_RING_TEST_CAPACITY));

	/* Act */
	void* pointer = ym_bench_spsc_ring_pop(&ring);

	/* Assert */
	TEST_ASSERT_NULL(pointer);

	ym_bench_spsc_ring_destroy(&ring);
}

void test_RunThreads_FourThreads_EachRunsOnceWithOwnArgument(void)
{
	/* Arrange */
	run_threads_test_argument_t arguments[RUN_THREADS_TEST_THREAD_COUNT];
	for (int thread_index = 0; thread_index < RUN_THREADS_TEST_THREAD_COUNT; thread_index++)
	{
		arguments[thread_index].thread_index = (uint64_t)thread_index;
		arguments[thread_index].result = 0;
	}

	/* Act */
	uint64_t elapsed = ym_bench_run_threads(RUN_THREADS_TEST_THREAD_COUNT,
		run_threads_test_main, arguments, sizeof(run_threads_test_argument_t));

	/* Assert */
	TEST_ASSERT_GREATER_OR_EQUAL_UINT64(0, elapsed);
	for (int thread_index = 0; thread_index < RUN_THREADS_TEST_THREAD_COUNT; thread_index++)
		TEST_ASSERT_EQUAL_UINT64((uint64_t)thread_index + 1, arguments[thread_index].result);
}

void run_bench_threads_tests(void)
{
	RUN_TEST(test_SpscRing_PushPop_PreservesOrder);
	RUN_TEST(test_SpscRing_Full_PushReturnsZero);
	RUN_TEST(test_SpscRing_Empty_PopReturnsNull);
	RUN_TEST(test_RunThreads_FourThreads_EachRunsOnceWithOwnArgument);
}