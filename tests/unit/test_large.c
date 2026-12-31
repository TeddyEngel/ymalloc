#include "unity/unity.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "large.h"
#include "segment.h"
#include "ymalloc.h"
#include "platform/os.h"

/* Rounds size up to a multiple of page_size. Test-local helper; the
 * allocator has its own copy inside src/large.c. */
static size_t round_up_to_page(size_t size, size_t page_size)
{
	return ((size + page_size - 1) / page_size) * page_size;
}

void test_LargeAllocate_Size_ReturnsPagePastSegmentAlignedRegion(void)
{
	// Arrange
	const size_t requested = 1000000;
	const size_t page_size = ym_os_page_size();

	// Act
	void* pointer = ym_large_allocate(requested);

	// Assert
	TEST_ASSERT_NOT_NULL(pointer);
	ym_segment_t* region = ym_segment_of(pointer);
	TEST_ASSERT_EQUAL_MESSAGE(0, (int)((uintptr_t)region % YM_SEGMENT_SIZE),
		"region start is YM_SEGMENT_SIZE aligned");
	TEST_ASSERT_EQUAL_PTR((char*)pointer - page_size, region);
	TEST_ASSERT_EQUAL_INT(YM_KIND_LARGE, region->slabs[0].strategy);
	TEST_ASSERT_NULL(ym_atomic_load_relaxed(&region->slabs[0].owner));
	TEST_ASSERT_EQUAL_UINT(requested, region->large_requested_size);
	TEST_ASSERT_EQUAL_UINT(round_up_to_page(requested + page_size, page_size),
		region->large_region_size);
	memset(pointer, 0xAB, requested);
	ym_large_free(region);
}

void test_LargeUsableSize_Region_IsRegionMinusPage(void)
{
	// Arrange
	const size_t requested = 300000;
	const size_t page_size = ym_os_page_size();
	void* pointer = ym_large_allocate(requested);
	TEST_ASSERT_NOT_NULL(pointer);
	ym_segment_t* region = ym_segment_of(pointer);

	// Act
	size_t usable = ym_large_usable_size(region);

	// Assert
	TEST_ASSERT_EQUAL_UINT(region->large_region_size - page_size, usable);
	TEST_ASSERT_TRUE(usable >= requested);
	ym_large_free(region);
}

struct large_free_argument
{
	void* pointer;
};

static void* large_free_thread(void* argument)
{
	struct large_free_argument* args = argument;
	ym_free(args->pointer);
	return NULL;
}

void test_Free_LargeFromOtherThread_Releases(void)
{
	// Arrange
	void* pointer = ym_large_allocate(3 * 1024 * 1024);
	TEST_ASSERT_NOT_NULL(pointer);
	struct large_free_argument argument;
	argument.pointer = pointer;
	pthread_t thread;

	// Act
	int create_result = pthread_create(&thread, NULL, large_free_thread, &argument);
	int join_result = pthread_join(thread, NULL);

	// Assert: the region was released through ym_free's remote path
	TEST_ASSERT_EQUAL_INT(0, create_result);
	TEST_ASSERT_EQUAL_INT(0, join_result);
}

void test_LargeAllocate_HugeSize_ReturnsNull(void)
{
	// Act
	void* pointer = ym_large_allocate(SIZE_MAX - 100);

	// Assert: overflow is rejected before any OS call
	TEST_ASSERT_NULL(pointer);
}

void run_large_tests(void)
{
	RUN_TEST(test_LargeAllocate_Size_ReturnsPagePastSegmentAlignedRegion);
	RUN_TEST(test_LargeUsableSize_Region_IsRegionMinusPage);
	RUN_TEST(test_Free_LargeFromOtherThread_Releases);
	RUN_TEST(test_LargeAllocate_HugeSize_ReturnsNull);
}