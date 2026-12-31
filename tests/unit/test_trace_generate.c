#include "unity/unity.h"

#include <stdint.h>
#include <stdlib.h>

#include "trace_generate.h"

/* Deterministic synthetic trace generator unit tests. */

#define TRACE_GENERATE_OPERATIONS 20000
#define TRACE_GENERATE_SEED 1
#define TRACE_GENERATE_BASE_POINTER 0x100000000ULL
#define TRACE_GENERATE_POINTER_STRIDE 16

static size_t allocation_index_of(uint64_t pointer)
{
	return (size_t) ((pointer - TRACE_GENERATE_BASE_POINTER) / TRACE_GENERATE_POINTER_STRIDE);
}

static void validate_generated_trace(const char* kind, size_t thread_count,
                                     int expect_cross_thread_frees, int expect_small_block_share)
{
	// Arrange
	ym_trace_record_t* records = NULL;
	size_t count = 0;

	// Act
	int result = ym_trace_generate(kind, TRACE_GENERATE_OPERATIONS, TRACE_GENERATE_SEED,
	                               &records, &count);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, result);
	TEST_ASSERT_NOT_NULL(records);
	TEST_ASSERT_TRUE(count > 0);

	size_t capacity = TRACE_GENERATE_OPERATIONS + 1;
	uint8_t* live = calloc(capacity, sizeof(uint8_t));
	uint32_t* allocation_thread = calloc(capacity, sizeof(uint32_t));
	uint64_t* allocation_size = calloc(capacity, sizeof(uint64_t));
	uint32_t* free_count = calloc(capacity, sizeof(uint32_t));
	TEST_ASSERT_NOT_NULL(live);
	TEST_ASSERT_NOT_NULL(allocation_thread);
	TEST_ASSERT_NOT_NULL(allocation_size);
	TEST_ASSERT_NOT_NULL(free_count);

	uint64_t previous_timestamp = 0;
	size_t highest_allocation_index = 0;
	size_t small_block_free_count = 0;
	size_t small_block_cross_thread_free_count = 0;

	for (size_t record_index = 0; record_index < count; record_index++)
	{
		ym_trace_record_t* record = &records[record_index];

		TEST_ASSERT_TRUE(record->timestamp > previous_timestamp);
		previous_timestamp = record->timestamp;

		TEST_ASSERT_TRUE(record->thread >= 1 && record->thread <= thread_count);

		size_t allocation_index = allocation_index_of(record->pointer);
		TEST_ASSERT_TRUE(allocation_index < capacity);

		if (record->operation == YM_TRACE_MALLOC)
		{
			TEST_ASSERT_TRUE(live[allocation_index] == 0);
			live[allocation_index] = 1;
			allocation_thread[allocation_index] = record->thread;
			allocation_size[allocation_index] = record->size;
			if (allocation_index > highest_allocation_index)
				highest_allocation_index = allocation_index;
		}
		else if (record->operation == YM_TRACE_FREE)
		{
			TEST_ASSERT_TRUE(live[allocation_index] == 1);
			TEST_ASSERT_TRUE(free_count[allocation_index] == 0);
			live[allocation_index] = 0;
			free_count[allocation_index]++;

			TEST_ASSERT_TRUE(record->size == 0);

			if (expect_cross_thread_frees)
				TEST_ASSERT_TRUE(record->thread != allocation_thread[allocation_index]);

			if (expect_small_block_share && allocation_size[allocation_index] <= 256)
			{
				small_block_free_count++;
				if (record->thread != allocation_thread[allocation_index])
					small_block_cross_thread_free_count++;
			}
		}
	}

	/* Every allocation is freed exactly once and nothing stays live. */
	for (size_t allocation_index = 0; allocation_index <= highest_allocation_index; allocation_index++)
	{
		TEST_ASSERT_TRUE(live[allocation_index] == 0);
		TEST_ASSERT_TRUE(free_count[allocation_index] == 1);
	}

	if (expect_small_block_share)
	{
		TEST_ASSERT_TRUE(small_block_free_count > 0);
		double cross_thread_share = (double) small_block_cross_thread_free_count
		                            / (double) small_block_free_count;
		TEST_ASSERT_TRUE(cross_thread_share >= 0.10 && cross_thread_share <= 0.30);
	}

	free(live);
	free(allocation_thread);
	free(allocation_size);
	free(free_count);
	free(records);
}

static void test_TraceGenerate_Uniform_ProducesConsistentTrace(void)
{
	validate_generated_trace("uniform", 4, 0, 0);
}

static void test_TraceGenerate_Bimodal_ProducesConsistentTrace(void)
{
	validate_generated_trace("bimodal", 4, 0, 0);
}

static void test_TraceGenerate_Webserver_ProducesConsistentTrace(void)
{
	validate_generated_trace("webserver", 8, 0, 1);
}

static void test_TraceGenerate_ProducerConsumer_ProducesConsistentTrace(void)
{
	validate_generated_trace("producer_consumer", 8, 1, 0);
}

static void test_TraceGenerate_UnknownKind_ReturnsMinusOne(void)
{
	// Arrange
	ym_trace_record_t* records = NULL;
	size_t count = 0;

	// Act
	int result = ym_trace_generate("no_such_kind", TRACE_GENERATE_OPERATIONS,
	                               TRACE_GENERATE_SEED, &records, &count);

	// Assert
	TEST_ASSERT_EQUAL_INT(-1, result);
	TEST_ASSERT_NULL(records);
}

static void test_TraceGenerate_ZeroOperations_ReturnsMinusOne(void)
{
	// Arrange
	ym_trace_record_t* records = NULL;
	size_t count = 0;

	// Act
	int result = ym_trace_generate("uniform", 0, TRACE_GENERATE_SEED, &records, &count);

	// Assert
	TEST_ASSERT_EQUAL_INT(-1, result);
	TEST_ASSERT_NULL(records);
}

void run_trace_generate_tests(void)
{
	RUN_TEST(test_TraceGenerate_Uniform_ProducesConsistentTrace);
	RUN_TEST(test_TraceGenerate_Bimodal_ProducesConsistentTrace);
	RUN_TEST(test_TraceGenerate_Webserver_ProducesConsistentTrace);
	RUN_TEST(test_TraceGenerate_ProducerConsumer_ProducesConsistentTrace);
	RUN_TEST(test_TraceGenerate_UnknownKind_ReturnsMinusOne);
	RUN_TEST(test_TraceGenerate_ZeroOperations_ReturnsMinusOne);
}