#include "unity/unity.h"

#include "bench_random.h"

#include <stdbool.h>
#include <stdint.h>

#define RANDOM_RANGE_TEST_COUNT 10000
#define RANDOM_BOUNDARY_TEST_COUNT 100000
#define RANDOM_SHUFFLE_COUNT 1000

void test_RandomNext_SameSeed_ProducesSameSequence(void)
{
	/* Arrange */
	ym_bench_random_t first_generator;
	ym_bench_random_t second_generator;
	ym_bench_random_seed(&first_generator, 12345);
	ym_bench_random_seed(&second_generator, 12345);

	for (int draw = 0; draw < 100; draw++)
	{
		/* Act */
		uint64_t first_value = ym_bench_random_next(&first_generator);
		uint64_t second_value = ym_bench_random_next(&second_generator);

		/* Assert */
		TEST_ASSERT_EQUAL_UINT64(first_value, second_value);
	}
}

void test_RandomSeed_ZeroSeed_ProducesNonZeroValues(void)
{
	/* Arrange */
	ym_bench_random_t generator;

	/* Act */
	ym_bench_random_seed(&generator, 0);

	/* Assert */
	for (int draw = 0; draw < 10; draw++)
	{
		uint64_t value = ym_bench_random_next(&generator);
		TEST_ASSERT_NOT_EQUAL_UINT64(0, value);
	}
}

void test_RandomRange_ManyDraws_StayWithinInclusiveBounds(void)
{
	/* Arrange */
	ym_bench_random_t generator;
	ym_bench_random_seed(&generator, 7);

	/* Act */
	for (int draw = 0; draw < RANDOM_RANGE_TEST_COUNT; draw++)
	{
		size_t value = ym_bench_random_range(&generator, 8, 1024);

		/* Assert */
		TEST_ASSERT_GREATER_OR_EQUAL_UINT64(8, (uint64_t)value);
		TEST_ASSERT_LESS_OR_EQUAL_UINT64(1024, (uint64_t)value);
	}
}

void test_RandomRange_InclusiveBounds_BothEndpointsReachable(void)
{
	/* Arrange */
	ym_bench_random_t generator;
	ym_bench_random_seed(&generator, 99);
	bool saw_minimum = false;
	bool saw_maximum = false;

	/* Act */
	for (int draw = 0; draw < RANDOM_BOUNDARY_TEST_COUNT; draw++)
	{
		size_t value = ym_bench_random_range(&generator, 8, 16);
		if (value == 8)
			saw_minimum = true;
		if (value == 16)
			saw_maximum = true;

		/* Assert */
		TEST_ASSERT_GREATER_OR_EQUAL_UINT64(8, (uint64_t)value);
		TEST_ASSERT_LESS_OR_EQUAL_UINT64(16, (uint64_t)value);
	}

	/* Assert */
	TEST_ASSERT_TRUE(saw_minimum);
	TEST_ASSERT_TRUE(saw_maximum);
}

void test_RandomShuffle_Values_IsPermutation(void)
{
	/* Arrange */
	size_t values[RANDOM_SHUFFLE_COUNT];
	size_t original[RANDOM_SHUFFLE_COUNT];
	bool seen[RANDOM_SHUFFLE_COUNT];
	for (size_t i = 0; i < RANDOM_SHUFFLE_COUNT; i++)
	{
		values[i] = i;
		original[i] = i;
		seen[i] = false;
	}

	ym_bench_random_t generator;
	ym_bench_random_seed(&generator, 42);

	/* Act */
	ym_bench_random_shuffle(&generator, values, RANDOM_SHUFFLE_COUNT);

	/* Assert */
	bool order_changed = false;
	for (size_t i = 0; i < RANDOM_SHUFFLE_COUNT; i++)
	{
		TEST_ASSERT_LESS_THAN_UINT(RANDOM_SHUFFLE_COUNT, (unsigned)values[i]);
		TEST_ASSERT_FALSE(seen[values[i]]);
		seen[values[i]] = true;
		if (values[i] != original[i])
			order_changed = true;
	}
	for (size_t i = 0; i < RANDOM_SHUFFLE_COUNT; i++)
		TEST_ASSERT_TRUE(seen[i]);
	TEST_ASSERT_TRUE(order_changed);
}

void run_bench_random_tests(void)
{
	RUN_TEST(test_RandomNext_SameSeed_ProducesSameSequence);
	RUN_TEST(test_RandomSeed_ZeroSeed_ProducesNonZeroValues);
	RUN_TEST(test_RandomRange_ManyDraws_StayWithinInclusiveBounds);
	RUN_TEST(test_RandomRange_InclusiveBounds_BothEndpointsReachable);
	RUN_TEST(test_RandomShuffle_Values_IsPermutation);
}