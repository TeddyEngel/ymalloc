#include "unity/unity.h"

#include "bench_limits.h"

void test_EffectiveOperations_SmallObjectSize_ReturnsRequested(void)
{
	/* Arrange */
	const size_t requested_operations = 100000;
	const size_t object_size = 64;

	/* Act */
	size_t effective_operations =
		ym_bench_effective_operations(requested_operations, object_size);

	/* Assert */
	/* 64 MiB / 64 B allows 1048576 live objects, above the request. */
	TEST_ASSERT_EQUAL_size_t(requested_operations, effective_operations);
}

void test_EffectiveOperations_LargeObjectSize_ReturnsLiveByteCap(void)
{
	/* Arrange */
	const size_t requested_operations = 1000000;
	const size_t object_size = 16384;

	/* Act */
	size_t effective_operations =
		ym_bench_effective_operations(requested_operations, object_size);

	/* Assert */
	/* 64 MiB / 16384 B = 4096 live objects. */
	TEST_ASSERT_EQUAL_size_t(4096, effective_operations);
}

void test_EffectiveOperations_ObjectAboveLiveBudget_ReturnsFloorOfOneThousand(void)
{
	/* Arrange */
	const size_t requested_operations = 100000;
	const size_t object_size = 131072; /* 64 MiB / 128 KiB = 512, below the floor */

	/* Act */
	size_t effective_operations =
		ym_bench_effective_operations(requested_operations, object_size);

	/* Assert */
	TEST_ASSERT_EQUAL_size_t(YM_BENCH_MINIMUM_EFFECTIVE_OPERATIONS, effective_operations);
}

void test_EffectiveOperations_ZeroObjectSize_TreatedAsOne(void)
{
	/* Arrange */
	const size_t requested_operations = 100000;

	/* Act */
	size_t with_zero_size = ym_bench_effective_operations(requested_operations, 0);
	size_t with_one_size = ym_bench_effective_operations(requested_operations, 1);

	/* Assert */
	TEST_ASSERT_EQUAL_size_t(with_one_size, with_zero_size);
	/* 64 MiB / 1 B is above the request, so the request passes through. */
	TEST_ASSERT_EQUAL_size_t(requested_operations, with_zero_size);
}

void run_bench_limits_tests(void)
{
	RUN_TEST(test_EffectiveOperations_SmallObjectSize_ReturnsRequested);
	RUN_TEST(test_EffectiveOperations_LargeObjectSize_ReturnsLiveByteCap);
	RUN_TEST(test_EffectiveOperations_ObjectAboveLiveBudget_ReturnsFloorOfOneThousand);
	RUN_TEST(test_EffectiveOperations_ZeroObjectSize_TreatedAsOne);
}