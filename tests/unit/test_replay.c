#include "unity/unity.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bench_allocator.h"
#include "replay.h"
#include "trace_file.h"
#include "trace_generate.h"

/* Trace replay unit tests. */

#define REPLAY_TEST_OPERATIONS 20000
#define REPLAY_TEST_SEED 1

#define REPLAY_TEST_POINTER_P1 0x100000010ULL
#define REPLAY_TEST_POINTER_P2 0x100000020ULL
#define REPLAY_TEST_POINTER_P3 0x100000030ULL
#define REPLAY_TEST_POINTER_UNKNOWN 0xdeadbeefULL

static void test_ReplayPrepare_SortedTrace_ResolvesDependencies(void)
{
	// Arrange
	ym_trace_record_t records[6];
	memset(records, 0, sizeof(records));

	records[0].timestamp = 1;
	records[0].pointer = REPLAY_TEST_POINTER_P1;
	records[0].size = 64;
	records[0].thread = 1;
	records[0].operation = YM_TRACE_MALLOC;

	records[1].timestamp = 2;
	records[1].pointer = REPLAY_TEST_POINTER_P2;
	records[1].size = 128;
	records[1].thread = 2;
	records[1].operation = YM_TRACE_MALLOC;

	records[2].timestamp = 3;
	records[2].pointer = REPLAY_TEST_POINTER_P1;
	records[2].thread = 2;
	records[2].operation = YM_TRACE_FREE;

	records[3].timestamp = 4;
	records[3].pointer = REPLAY_TEST_POINTER_P3;
	records[3].argument = REPLAY_TEST_POINTER_P2;
	records[3].size = 256;
	records[3].thread = 2;
	records[3].operation = YM_TRACE_REALLOC;

	records[4].timestamp = 5;
	records[4].pointer = REPLAY_TEST_POINTER_P3;
	records[4].thread = 2;
	records[4].operation = YM_TRACE_FREE;

	records[5].timestamp = 6;
	records[5].pointer = REPLAY_TEST_POINTER_UNKNOWN;
	records[5].thread = 2;
	records[5].operation = YM_TRACE_FREE;

	ym_trace_t trace = { records, 6 };
	ym_replay_plan_t plan;

	// Act
	int result = ym_replay_prepare(&trace, &plan);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, result);
	TEST_ASSERT_EQUAL_PTR(records, plan.records);
	TEST_ASSERT_TRUE(plan.count == 6);

	TEST_ASSERT_TRUE(plan.dependency[0] == -1); /* the first malloc produces nothing */
	TEST_ASSERT_TRUE(plan.dependency[1] == -1);
	TEST_ASSERT_TRUE(plan.dependency[2] == 0);  /* free of p1 -> the first malloc */
	TEST_ASSERT_TRUE(plan.dependency[3] == 1);  /* realloc of p2 -> the second malloc */
	TEST_ASSERT_TRUE(plan.dependency[4] == 3);  /* free of p3 -> the realloc */
	TEST_ASSERT_TRUE(plan.dependency[5] == -1); /* free of an unknown pointer */
	TEST_ASSERT_TRUE(plan.dropped == 1);

	TEST_ASSERT_EQUAL_UINT32(2, plan.thread_count);
	const uint32_t expected_thread_of_event[6] = { 0, 1, 1, 1, 1, 1 };
	for (size_t index = 0; index < 6; index++)
		TEST_ASSERT_EQUAL_UINT32(expected_thread_of_event[index], plan.thread_of_event[index]);

	ym_replay_plan_destroy(&plan);
}

static void run_replay_run_test(const char* kind)
{
	// Arrange
	ym_trace_record_t* records = NULL;
	size_t count = 0;
	int generate_result = ym_trace_generate(kind, REPLAY_TEST_OPERATIONS, REPLAY_TEST_SEED,
	                                        &records, &count);
	TEST_ASSERT_EQUAL_INT(0, generate_result);
	TEST_ASSERT_NOT_NULL(records);

	ym_trace_t trace = { records, count };
	ym_trace_sort_by_timestamp(&trace);

	ym_replay_plan_t plan;
	int prepare_result = ym_replay_prepare(&trace, &plan);
	TEST_ASSERT_EQUAL_INT(0, prepare_result);
	TEST_ASSERT_TRUE(plan.dropped == 0);

	const ym_bench_allocator_t* ymalloc_allocator = ym_bench_find_allocator("ymalloc");
	TEST_ASSERT_NOT_NULL(ymalloc_allocator);

	const ym_bench_allocator_t* system_allocator = ym_bench_find_allocator("system");
	TEST_ASSERT_NOT_NULL(system_allocator);

	// Act
	uint64_t ymalloc_elapsed = ym_replay_run(&plan, ymalloc_allocator);
	uint64_t system_elapsed = ym_replay_run(&plan, system_allocator);

	// Assert
	TEST_ASSERT_TRUE(ymalloc_elapsed > 0);
	TEST_ASSERT_TRUE(system_elapsed > 0);

	ym_replay_plan_destroy(&plan);
	ym_trace_destroy(&trace);
}

static void test_ReplayRun_ProducerConsumerTrace_ReturnsPositiveElapsed(void)
{
	run_replay_run_test("producer_consumer");
}

static void test_ReplayRun_WebserverTrace_ReturnsPositiveElapsed(void)
{
	run_replay_run_test("webserver");
}

void run_replay_tests(void)
{
	RUN_TEST(test_ReplayPrepare_SortedTrace_ResolvesDependencies);
	RUN_TEST(test_ReplayRun_ProducerConsumerTrace_ReturnsPositiveElapsed);
	RUN_TEST(test_ReplayRun_WebserverTrace_ReturnsPositiveElapsed);
}