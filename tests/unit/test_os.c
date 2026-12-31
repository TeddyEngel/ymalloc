#include "unity/unity.h"

#include "platform/os.h"
#include "ym_common.h"

#include <stdint.h>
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

void test_OsNowNanoseconds_TwoCalls_IsMonotonic(void)
{
	// Act
	uint64_t first_call = ym_os_now_nanoseconds();
	uint64_t second_call = ym_os_now_nanoseconds();

	// Assert: the monotonic clock never goes backwards
	TEST_ASSERT_TRUE(second_call >= first_call);
}

void run_os_tests(void)
{
	RUN_TEST(test_PageSize_Always_IsPowerOfTwoAndAtLeast4096);
	RUN_TEST(test_OsNowNanoseconds_TwoCalls_IsMonotonic);
	RUN_TEST(test_ReserveAligned_SegmentAlignment_ReturnsAlignedPointer);
	RUN_TEST(test_ReserveAligned_Memory_IsZeroedAndWritable);
	RUN_TEST(test_ReserveAligned_ManyReservations_AllAligned);
	RUN_TEST(test_ReserveAligned_SizeNotPageMultiple_ReturnsNull);
	RUN_TEST(test_ReserveAligned_AlignmentNotPowerOfTwo_ReturnsNull);
	RUN_TEST(test_ReserveAligned_SmallAlignment_ReturnsPageAligned);
	RUN_TEST(test_Release_AfterReserve_AddressCanBeReservedAgain);
}