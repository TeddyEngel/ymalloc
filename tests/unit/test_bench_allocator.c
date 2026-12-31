#include "unity/unity.h"

#include "bench_allocator.h"

#include <stddef.h>
#include <string.h>

void test_FindAllocator_System_ReturnsWorkingAllocator(void)
{
	/* Arrange */
	const ym_bench_allocator_t* allocator = ym_bench_find_allocator("system");

	/* Act */
	TEST_ASSERT_NOT_NULL(allocator);
	void* pointer = allocator->allocate(64);
	TEST_ASSERT_NOT_NULL(pointer);
	((volatile char*)pointer)[0] = 'x';
	TEST_ASSERT_EQUAL_CHAR('x', ((char*)pointer)[0]);
	allocator->release(pointer);
}

void test_FindAllocator_UnknownName_ReturnsNull(void)
{
	/* Act */
	const ym_bench_allocator_t* allocator = ym_bench_find_allocator("no_such_allocator");

	/* Assert */
	TEST_ASSERT_NULL(allocator);
}

void test_AllocatorAt_IndexZero_IsSystem(void)
{
	/* Arrange */
	TEST_ASSERT_GREATER_THAN_UINT(0, (unsigned)ym_bench_allocator_count());

	/* Act */
	const ym_bench_allocator_t* allocator = ym_bench_allocator_at(0);

	/* Assert */
	TEST_ASSERT_NOT_NULL(allocator);
	TEST_ASSERT_EQUAL_STRING("system", allocator->name);
	TEST_ASSERT_NULL(ym_bench_allocator_at(ym_bench_allocator_count()));
}

void test_FindAllocator_Ymalloc_ReturnsWorkingAllocator(void)
{
	/* Arrange */
	const ym_bench_allocator_t* allocator = ym_bench_find_allocator("ymalloc");

	/* Act */
	TEST_ASSERT_NOT_NULL(allocator);
	void* pointer = allocator->allocate(64);
	TEST_ASSERT_NOT_NULL(pointer);
	((volatile char*)pointer)[0] = 'x';
	TEST_ASSERT_EQUAL_CHAR('x', ((char*)pointer)[0]);
	allocator->release(pointer);
}

void run_bench_allocator_tests(void)
{
	RUN_TEST(test_FindAllocator_System_ReturnsWorkingAllocator);
	RUN_TEST(test_FindAllocator_Ymalloc_ReturnsWorkingAllocator);
	RUN_TEST(test_FindAllocator_UnknownName_ReturnsNull);
	RUN_TEST(test_AllocatorAt_IndexZero_IsSystem);
}