#include "unity/unity.h"

#include "platform/os.h"
#include "ym_common.h"

#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

void test_PageSize_Always_IsPowerOfTwoAndAtLeast4096(void)
{
	// Arrange
	size_t page_size = ym_os_page_size();

	// Act
	size_t second_call_page_size = ym_os_page_size();

	// Assert
	TEST_ASSERT_EQUAL(page_size, second_call_page_size);
	TEST_ASSERT_TRUE(page_size >= 4096);
	TEST_ASSERT_TRUE((page_size & (page_size - 1)) == 0);
}

void test_ReserveAligned_SegmentAlignment_ReturnsAlignedPointer(void)
{
	// Arrange
	const size_t size = YM_SEGMENT_SIZE;
	const size_t alignment = YM_SEGMENT_SIZE;

	// Act
	void* address = ym_os_reserve_aligned(size, alignment);

	// Assert
	TEST_ASSERT_NOT_NULL(address);
	TEST_ASSERT_EQUAL_UINT((uintptr_t)0, (uintptr_t)address % alignment);

	ym_os_release(address, size);
}

void test_ReserveAligned_Memory_IsZeroedAndWritable(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();

	// Act
	void* address = ym_os_reserve_aligned(page_size, page_size);
	TEST_ASSERT_NOT_NULL(address);

	unsigned char* bytes = (unsigned char*)address;
	unsigned char first_byte = bytes[0];
	unsigned char last_byte = bytes[page_size - 1];

	// Assert
	TEST_ASSERT_EQUAL_UINT(0, first_byte);
	TEST_ASSERT_EQUAL_UINT(0, last_byte);

	bytes[0] = 0xAB;
	bytes[page_size - 1] = 0xCD;
	TEST_ASSERT_EQUAL_UINT(0xAB, bytes[0]);
	TEST_ASSERT_EQUAL_UINT(0xCD, bytes[page_size - 1]);

	ym_os_release(address, page_size);
}

void test_ReserveAligned_ManyReservations_AllAligned(void)
{
	// Arrange
	const size_t size = YM_SEGMENT_SIZE;
	const size_t alignment = YM_SEGMENT_SIZE;
	const int reservation_count = 32;

	// Act and Assert
	for (int i = 0; i < reservation_count; i++)
	{
		void* address = ym_os_reserve_aligned(size, alignment);
		TEST_ASSERT_NOT_NULL(address);
		TEST_ASSERT_EQUAL_UINT((uintptr_t)0, (uintptr_t)address % alignment);

		ym_os_release(address, size);
	}
}

void test_ReserveAligned_SizeNotPageMultiple_ReturnsNull(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();
	const size_t size = page_size + 1;

	// Act
	void* address = ym_os_reserve_aligned(size, page_size);

	// Assert
	TEST_ASSERT_NULL(address);
}

void test_ReserveAligned_AlignmentNotPowerOfTwo_ReturnsNull(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();
	const size_t alignment = 3 * page_size;

	// Act
	void* address = ym_os_reserve_aligned(page_size, alignment);

	// Assert
	TEST_ASSERT_NULL(address);
}

void test_ReserveAligned_SmallAlignment_ReturnsPageAligned(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();

	// Act
	void* address = ym_os_reserve_aligned(page_size, page_size);

	// Assert
	TEST_ASSERT_NOT_NULL(address);
	TEST_ASSERT_EQUAL_UINT((uintptr_t)0, (uintptr_t)address % page_size);

	ym_os_release(address, page_size);
}

void test_Release_AfterReserve_AddressCanBeReservedAgain(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();

	// Act
	void* first_address = ym_os_reserve_aligned(page_size, page_size);
	TEST_ASSERT_NOT_NULL(first_address);
	ym_os_release(first_address, page_size);

	void* second_address = ym_os_reserve_aligned(page_size, page_size);

	// Assert
	TEST_ASSERT_NOT_NULL(second_address);

	ym_os_release(second_address, page_size);
}

void test_OsDecommit_ThenRecommit_MemoryIsWritable(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();
	const size_t page_count = 8;
	void* address = ym_os_reserve_aligned(page_count * page_size, page_size);
	TEST_ASSERT_NOT_NULL(address);
	memset(address, 0xAB, page_count * page_size);

	void* middle_address = (unsigned char*)address + 2 * page_size;
	const size_t middle_size = 4 * page_size;

	// Act
	ym_os_decommit(middle_address, middle_size);
	ym_os_recommit(middle_address, middle_size);

	// Assert: every byte of the decommitted-then-recommitted pages is writable
	for (size_t offset = 0; offset < middle_size; offset++)
		((unsigned char*)middle_address)[offset] = 0xCD;
	for (size_t offset = 0; offset < middle_size; offset++)
		TEST_ASSERT_EQUAL_UINT(0xCD, ((unsigned char*)middle_address)[offset]);

	// Pages outside the range are untouched
	TEST_ASSERT_EQUAL_UINT(0xAB, ((unsigned char*)address)[0]);
	TEST_ASSERT_EQUAL_UINT(0xAB, ((unsigned char*)address)[page_count * page_size - 1]);

	ym_os_release(address, page_count * page_size);
}

static int count_resident_pages(void* address, size_t size)
{
	const size_t page_size = ym_os_page_size();
	const size_t page_count = size / page_size;
	int resident_count = 0;

#ifdef __APPLE__
	/* macOS mincore writes one char per page, bit 0 set when resident */
	char vector[page_count];
	if (mincore(address, size, vector) != 0)
		return -1;
	for (size_t page_index = 0; page_index < page_count; page_index++)
	{
		if (vector[page_index] & 1)
			resident_count++;
	}
#else
	/* Linux mincore packs eight residency bits into each char */
	char vector[(page_count + 7) / 8];
	if (mincore(address, size, vector) != 0)
		return -1;
	for (size_t page_index = 0; page_index < page_count; page_index++)
	{
		char bit = (char)(1u << (page_index % 8));
		if (vector[page_index / 8] & bit)
			resident_count++;
	}
#endif

	return resident_count;
}

void test_OsDecommit_TouchedPages_ResidentSizeDrops(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();
	const size_t page_count = 256;
	void* address = ym_os_reserve_aligned(page_count * page_size, page_size);
	TEST_ASSERT_NOT_NULL(address);
	memset(address, 0xAB, page_count * page_size);

	int resident_before = count_resident_pages(address, page_count * page_size);
	TEST_ASSERT_EQUAL_INT((int)page_count, resident_before);

	// Act: decommit the whole range and do not touch it again
	ym_os_decommit(address, page_count * page_size);

	// Assert: at least half the pages stop being resident
	int resident_after = count_resident_pages(address, page_count * page_size);
	TEST_ASSERT_TRUE(resident_after >= 0);
	TEST_ASSERT_TRUE(resident_after * 2 < resident_before);

	ym_os_release(address, page_count * page_size);
}

void test_OsNowNanoseconds_TwoCalls_IsMonotonic(void)
{
	// Act
	uint64_t first_call = ym_os_now_nanoseconds();
	uint64_t second_call = ym_os_now_nanoseconds();

	// Assert: the monotonic clock never goes backwards
	TEST_ASSERT_TRUE(second_call >= first_call);
}

void test_OsNowCoarseNanoseconds_AfterTenMilliseconds_AdvancesAtLeastFiveMilliseconds(void)
{
	// Arrange
	uint64_t first_call = ym_os_now_coarse_nanoseconds();
	struct timespec pause = { 0, 10000000 };

	// Act
	nanosleep(&pause, NULL);
	uint64_t second_call = ym_os_now_coarse_nanoseconds();

	// Assert: coarse, but monotonic and in nanoseconds
	TEST_ASSERT_TRUE(second_call >= first_call + 5000000);
}

void run_os_tests(void)
{
	RUN_TEST(test_PageSize_Always_IsPowerOfTwoAndAtLeast4096);
	RUN_TEST(test_OsNowNanoseconds_TwoCalls_IsMonotonic);
	RUN_TEST(test_OsNowCoarseNanoseconds_AfterTenMilliseconds_AdvancesAtLeastFiveMilliseconds);
	RUN_TEST(test_ReserveAligned_SegmentAlignment_ReturnsAlignedPointer);
	RUN_TEST(test_ReserveAligned_Memory_IsZeroedAndWritable);
	RUN_TEST(test_ReserveAligned_ManyReservations_AllAligned);
	RUN_TEST(test_ReserveAligned_SizeNotPageMultiple_ReturnsNull);
	RUN_TEST(test_ReserveAligned_AlignmentNotPowerOfTwo_ReturnsNull);
	RUN_TEST(test_ReserveAligned_SmallAlignment_ReturnsPageAligned);
	RUN_TEST(test_Release_AfterReserve_AddressCanBeReservedAgain);
	RUN_TEST(test_OsDecommit_ThenRecommit_MemoryIsWritable);
	RUN_TEST(test_OsDecommit_TouchedPages_ResidentSizeDrops);
}