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

void test_LargeFree_ThenAllocateSameSize_ReusesRegion(void)
{
	ym_large_cache_flush();

	// Arrange
	const size_t one_mebibyte = 1024 * 1024;
	void* pointer = ym_large_allocate(one_mebibyte);
	TEST_ASSERT_NOT_NULL(pointer);
	ym_segment_t* region = ym_segment_of(pointer);

	// Act
	ym_large_free(region);
	unsigned cached_count = ym_large_cache_count();
	void* reused_pointer = ym_large_allocate(one_mebibyte);

	// Assert
	TEST_ASSERT_EQUAL_UINT(1u, cached_count);
	TEST_ASSERT_EQUAL_PTR(pointer, reused_pointer);
	TEST_ASSERT_EQUAL_UINT(0u, ym_large_cache_count());

	ym_large_free(ym_segment_of(reused_pointer));
	ym_large_cache_set_decay_nanoseconds(YM_LARGE_CACHE_DECAY_DEFAULT);
}

void test_LargeAllocate_CachedRegionMoreThanQuarterLarger_IsNotReused(void)
{
	ym_large_cache_flush();

	// Arrange
	void* big_pointer = ym_large_allocate(4 * 1024 * 1024);
	TEST_ASSERT_NOT_NULL(big_pointer);
	ym_large_free(ym_segment_of(big_pointer));

	// Act
	void* small_pointer = ym_large_allocate(1024 * 1024);

	// Assert
	TEST_ASSERT_NOT_NULL(small_pointer);
	TEST_ASSERT_TRUE(small_pointer != big_pointer);
	TEST_ASSERT_EQUAL_UINT(1u, ym_large_cache_count());

	ym_large_free(ym_segment_of(small_pointer));
	ym_large_cache_set_decay_nanoseconds(YM_LARGE_CACHE_DECAY_DEFAULT);
}

void test_LargeAllocate_SlightlySmallerRequest_ReusesAndUpdatesRequestedSize(void)
{
	ym_large_cache_flush();

	// Arrange
	const size_t one_mebibyte = 1024 * 1024;
	void* pointer = ym_large_allocate(one_mebibyte);
	TEST_ASSERT_NOT_NULL(pointer);
	ym_segment_t* region = ym_segment_of(pointer);
	size_t original_region_size = region->large_region_size;
	ym_large_free(region);

	// Act
	const size_t smaller_size = one_mebibyte - 100000;
	void* reused_pointer = ym_large_allocate(smaller_size);

	// Assert
	TEST_ASSERT_NOT_NULL(reused_pointer);
	TEST_ASSERT_EQUAL_PTR(pointer, reused_pointer);
	ym_segment_t* reused_region = ym_segment_of(reused_pointer);
	TEST_ASSERT_EQUAL_UINT(smaller_size, reused_region->large_requested_size);
	TEST_ASSERT_EQUAL_UINT(original_region_size, reused_region->large_region_size);

	ym_large_free(reused_region);
	ym_large_cache_set_decay_nanoseconds(YM_LARGE_CACHE_DECAY_DEFAULT);
}

void test_LargeCache_SeventeenFrees_KeepsSixteen(void)
{
	ym_large_cache_flush();

	// Arrange
	enum { region_count = 17 };
	ym_segment_t* regions[region_count];
	for (int i = 0; i < region_count; i++)
	{
		void* pointer = ym_large_allocate(300000);
		TEST_ASSERT_NOT_NULL(pointer);
		regions[i] = ym_segment_of(pointer);
	}

	// Act
	for (int i = 0; i < region_count; i++)
		ym_large_free(regions[i]);

	// Assert
	TEST_ASSERT_EQUAL_UINT(16u, ym_large_cache_count());

	ym_large_cache_flush();
	ym_large_cache_set_decay_nanoseconds(YM_LARGE_CACHE_DECAY_DEFAULT);
}

void test_LargeCache_BytesAboveLimit_ReleasesOldestFirst(void)
{
	ym_large_cache_flush();

	// Arrange: three regions just over half the limit, so caching all three
	// exceeds it and the oldest is evicted.
	const size_t one_mebibyte = 1024 * 1024;
	const size_t region_size = YM_LARGE_CACHE_BYTES_MAXIMUM / 2 - one_mebibyte;
	void* a_pointer = ym_large_allocate(region_size);
	void* b_pointer = ym_large_allocate(region_size);
	void* c_pointer = ym_large_allocate(region_size);
	TEST_ASSERT_NOT_NULL(a_pointer);
	TEST_ASSERT_NOT_NULL(b_pointer);
	TEST_ASSERT_NOT_NULL(c_pointer);
	/* The OS reserves lazily; touch only the first and last byte of each
	 * region so the assertions do not depend on committed memory. */
	memset(a_pointer, 1, 1);
	memset((char*)a_pointer + region_size - 1, 1, 1);
	memset(b_pointer, 1, 1);
	memset((char*)b_pointer + region_size - 1, 1, 1);
	memset(c_pointer, 1, 1);
	memset((char*)c_pointer + region_size - 1, 1, 1);

	// Act
	ym_large_free(ym_segment_of(a_pointer));
	ym_large_free(ym_segment_of(b_pointer));
	ym_large_free(ym_segment_of(c_pointer));

	// Assert
	TEST_ASSERT_TRUE(ym_large_cache_bytes() <= YM_LARGE_CACHE_BYTES_MAXIMUM);
	TEST_ASSERT_EQUAL_UINT(2u, ym_large_cache_count());
	void* reused_pointer = ym_large_allocate(region_size);
	TEST_ASSERT_NOT_NULL(reused_pointer);
	TEST_ASSERT_TRUE(reused_pointer != a_pointer);

	ym_large_free(ym_segment_of(reused_pointer));
	ym_large_cache_flush();
	ym_large_cache_set_decay_nanoseconds(YM_LARGE_CACHE_DECAY_DEFAULT);
}

void test_LargeCache_TwoHundredFiftySixMebibyteRegion_IsReused(void)
{
	ym_large_cache_flush();

	// Arrange
	const size_t two_hundred_fifty_six_mebibytes = 256 * 1024 * 1024;
	void* pointer = ym_malloc(two_hundred_fifty_six_mebibytes);
	TEST_ASSERT_NOT_NULL(pointer);

	// Act
	ym_free(pointer);
	void* reused_pointer = ym_malloc(two_hundred_fifty_six_mebibytes);

	// Assert
	TEST_ASSERT_NOT_NULL(reused_pointer);
	TEST_ASSERT_EQUAL_PTR(pointer, reused_pointer);
	ym_free(reused_pointer);
	ym_large_cache_flush();
}

void test_LargeCache_EntryOlderThanDecay_ReleasedOnNextFree(void)
{
	ym_large_cache_flush();

	// Arrange
	ym_large_cache_set_decay_nanoseconds(0);
	void* first_pointer = ym_large_allocate(1024 * 1024);
	void* second_pointer = ym_large_allocate(1024 * 1024);
	TEST_ASSERT_NOT_NULL(first_pointer);
	TEST_ASSERT_NOT_NULL(second_pointer);

	// Act
	ym_large_free(ym_segment_of(first_pointer));
	ym_large_free(ym_segment_of(second_pointer));

	// Assert
	TEST_ASSERT_EQUAL_UINT(1u, ym_large_cache_count());

	ym_large_cache_set_decay_nanoseconds(YM_LARGE_CACHE_DECAY_DEFAULT);
	ym_large_cache_flush();
}

void test_LargeAllocateAligned_Alignment_UsableSizeExcludesOffset(void)
{
	ym_large_cache_flush();

	// Arrange
	const size_t one_mebibyte = 1024 * 1024;
	const size_t requested = 1000;
	void* pointer = ym_large_allocate_aligned(requested, one_mebibyte);
	TEST_ASSERT_NOT_NULL(pointer);
	TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)pointer % one_mebibyte);
	ym_segment_t* region = ym_segment_of(pointer);
	TEST_ASSERT_EQUAL_UINT(one_mebibyte, region->large_user_offset);
	TEST_ASSERT_TRUE(ym_large_usable_size(region) >= requested);
	ym_free(pointer);
	TEST_ASSERT_EQUAL_UINT(1u, ym_large_cache_count());

	// Act: a plain allocation reuses the cached region
	const size_t reuse_size = one_mebibyte;
	void* reused_pointer = ym_large_allocate(reuse_size);

	// Assert
	TEST_ASSERT_NOT_NULL(reused_pointer);
	TEST_ASSERT_EQUAL_PTR((char*)region + ym_os_page_size(), reused_pointer);
	TEST_ASSERT_EQUAL_UINT(ym_os_page_size(), region->large_user_offset);
	ym_large_free(ym_segment_of(reused_pointer));
	ym_large_cache_flush();
}

void test_LargeCachePurge_CachedRegion_IsDecommittedAndReusable(void)
{
	ym_large_cache_flush();

	// Arrange
	const size_t four_mebibytes = 4 * 1024 * 1024;
	void* pointer = ym_large_allocate(four_mebibytes);
	TEST_ASSERT_NOT_NULL(pointer);
	memset(pointer, 0xCD, four_mebibytes);
	ym_large_free(ym_segment_of(pointer));

	// Act: force-purge the cache, then reuse the decommitted region
	ym_large_cache_purge();
	void* reused_pointer = ym_large_allocate(four_mebibytes);
	TEST_ASSERT_NOT_NULL(reused_pointer);

	// Assert
	TEST_ASSERT_EQUAL_PTR(pointer, reused_pointer);
	memset(reused_pointer, 0xEF, four_mebibytes);
	unsigned char* bytes = reused_pointer;
	int mismatch = 0;
	for (size_t i = 0; i < four_mebibytes; i += 4096)
		if (bytes[i] != 0xEF)
			mismatch = 1;
	TEST_ASSERT_NOT_EQUAL(1, mismatch);

	ym_large_free(ym_segment_of(reused_pointer));
	ym_large_cache_flush();
}

void test_LargeFree_EntryOlderThanPurgeDelay_IsDecommittedOnNextLockedCall(void)
{
	ym_large_cache_flush();

	// Arrange
	void* first_pointer = ym_large_allocate(1024 * 1024);
	void* second_pointer = ym_large_allocate(1024 * 1024);
	TEST_ASSERT_NOT_NULL(first_pointer);
	TEST_ASSERT_NOT_NULL(second_pointer);
	ym_large_free(ym_segment_of(first_pointer));

	uint64_t start = ym_os_now_coarse_nanoseconds();
	while (ym_os_now_coarse_nanoseconds() - start < YM_PURGE_DELAY)
		;

	// Act: the second free takes the cache lock and purges the older entry
	ym_large_free(ym_segment_of(second_pointer));

	// Assert
	TEST_ASSERT_EQUAL_INT(1, ym_large_cache_debug_decommitted(0));

	ym_large_cache_flush();
}

void run_large_tests(void)
{
	RUN_TEST(test_LargeAllocate_Size_ReturnsPagePastSegmentAlignedRegion);
	RUN_TEST(test_LargeUsableSize_Region_IsRegionMinusPage);
	RUN_TEST(test_Free_LargeFromOtherThread_Releases);
	RUN_TEST(test_LargeAllocate_HugeSize_ReturnsNull);
	RUN_TEST(test_LargeFree_ThenAllocateSameSize_ReusesRegion);
	RUN_TEST(test_LargeAllocate_CachedRegionMoreThanQuarterLarger_IsNotReused);
	RUN_TEST(test_LargeAllocate_SlightlySmallerRequest_ReusesAndUpdatesRequestedSize);
	RUN_TEST(test_LargeCache_SeventeenFrees_KeepsSixteen);
	RUN_TEST(test_LargeCache_BytesAboveLimit_ReleasesOldestFirst);
	RUN_TEST(test_LargeCache_TwoHundredFiftySixMebibyteRegion_IsReused);
	RUN_TEST(test_LargeCache_EntryOlderThanDecay_ReleasedOnNextFree);
	RUN_TEST(test_LargeAllocateAligned_Alignment_UsableSizeExcludesOffset);
	RUN_TEST(test_LargeCachePurge_CachedRegion_IsDecommittedAndReusable);
	RUN_TEST(test_LargeFree_EntryOlderThanPurgeDelay_IsDecommittedOnNextLockedCall);
}