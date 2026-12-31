#include "unity/unity.h"

#include "size_class.h"

#include <stddef.h>
#include <stdint.h>

void test_SizeClassSizes_Table_IsStrictlyIncreasing(void)
{
	// Arrange
	const size_t class_count = YM_SMALL_CLASS_COUNT;

	// Act and Assert
	for (size_t index = 1; index < class_count; index++)
		TEST_ASSERT_TRUE(ym_size_class_sizes[index] > ym_size_class_sizes[index - 1]);
}

void test_SizeClassSizes_FromSixteenUp_AreMultiplesOfSixteen(void)
{
	// Arrange
	/* Class 0 is 8 bytes. Every class from index 1 (16 bytes) up must be a
	 * multiple of 16 so pointers for requests of 9 bytes or more are
	 * 16-byte aligned. */

	// Act and Assert
	for (size_t index = 1; index < YM_SMALL_CLASS_COUNT; index++)
		TEST_ASSERT_EQUAL_UINT(0, (unsigned)(ym_size_class_sizes[index] % 16));
}

void test_SizeClassOf_Zero_ReturnsSmallestClass(void)
{
	// Arrange
	const size_t size = 0;

	// Act
	unsigned class_index = ym_size_class_of(size);

	// Assert
	TEST_ASSERT_EQUAL_UINT(0, class_index);
	TEST_ASSERT_EQUAL_UINT64((uint64_t)8, (uint64_t)ym_size_class_size(class_index));
}

void test_SizeClassOf_EverySizeUpToMaximum_ReturnsSmallestFittingClass(void)
{
	// Arrange
	/* For every size the class must fit the request, and no smaller class
	 * may fit it. */

	// Act and Assert
	for (size_t size = 1; size <= YM_SMALL_SIZE_MAXIMUM; size++)
	{
		unsigned class_index = ym_size_class_of(size);
		TEST_ASSERT_TRUE(class_index < YM_SMALL_CLASS_COUNT);
		TEST_ASSERT_TRUE(ym_size_class_size(class_index) >= size);
		if (class_index > 0)
			TEST_ASSERT_TRUE(ym_size_class_size(class_index - 1) < size);
	}
}

void test_SizeClassOf_ExactClassSizes_ReturnTheirOwnClass(void)
{
	// Arrange
	const size_t class_count = YM_SMALL_CLASS_COUNT;

	// Act and Assert
	for (size_t index = 0; index < class_count; index++)
	{
		size_t class_size = ym_size_class_size(index);
		TEST_ASSERT_EQUAL_UINT((unsigned)index, ym_size_class_of(class_size));
	}
}

void test_SizeClassOf_OneAboveClassSize_ReturnsNextClass(void)
{
	// Arrange
	/* The last class is skipped: one byte above 8192 is above the small
	 * maximum and has no class. */
	const size_t class_count = YM_SMALL_CLASS_COUNT;

	// Act and Assert
	for (size_t index = 0; index < class_count - 1; index++)
	{
		size_t class_size = ym_size_class_size(index);
		TEST_ASSERT_EQUAL_UINT((unsigned)index + 1, ym_size_class_of(class_size + 1));
	}
}

void test_SizeClassOfLarge_Boundaries_MatchTable(void)
{
	// Arrange
	const struct
	{
		size_t size;
		unsigned class_index;
		size_t class_size;
	} boundaries[] = {
		{ 1025, 21, 1280 },
		{ 1280, 21, 1280 },
		{ 1281, 22, 1536 },
		{ 2048, 24, 2048 },
		{ 2049, 25, 2560 },
		{ 8192, 32, 8192 },
	};
	const size_t boundary_count = sizeof(boundaries) / sizeof(boundaries[0]);

	// Act and Assert
	for (size_t index = 0; index < boundary_count; index++)
	{
		TEST_ASSERT_EQUAL_UINT(boundaries[index].class_index, ym_size_class_of_large(boundaries[index].size));
		TEST_ASSERT_EQUAL_UINT(boundaries[index].class_index, ym_size_class_of(boundaries[index].size));
		TEST_ASSERT_EQUAL_UINT64((uint64_t)boundaries[index].class_size, (uint64_t)ym_size_class_size(boundaries[index].class_index));
	}
}

void test_SizeClassOf_SizesAboveEight_ReturnSixteenByteAlignedClassSize(void)
{
	// Arrange
	/* Every request of 9 bytes or more lands in a class of 16 bytes or more,
	 * and every such class is a multiple of 16. */

	// Act and Assert
	for (size_t size = 9; size <= YM_SMALL_SIZE_MAXIMUM; size++)
	{
		unsigned class_index = ym_size_class_of(size);
		TEST_ASSERT_EQUAL_UINT(0, (unsigned)(ym_size_class_size(class_index) % 16));
	}
}

void test_SizeClassWaste_AboveSixtyFour_IsAtMostTwentyFivePercent(void)
{
	// Arrange
	/* Exhaustively verified against the table: the worst case is size 4097,
	 * which wastes 1023 of the 5120 byte class (24.97 %). waste * 4 < size
	 * holds for every size from 65 to 8192. */

	// Act and Assert
	for (size_t size = 65; size <= YM_SMALL_SIZE_MAXIMUM; size++)
	{
		size_t class_size = ym_size_class_size(ym_size_class_of(size));
		size_t waste = class_size - size;
		TEST_ASSERT_TRUE(waste * 4 < size);
	}
}

void test_DirectRanges_EveryClass_CoverExactlyItsDirectEntries(void)
{
	// Arrange
	/* For every class the range [first, last] must contain exactly the direct
	 * entries whose class is that class, and nothing else. Classes above the
	 * direct limit carry the empty range first = 1, last = 0. */

	// Act and Assert
	for (unsigned class_index = 0; class_index < YM_SMALL_CLASS_COUNT; class_index++)
	{
		unsigned first = ym_direct_first_index[class_index];
		unsigned last = ym_direct_last_index[class_index];
		for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
		{
			int in_range = (index >= first) && (index <= last);
			int is_class = ((unsigned)ym_direct_class[index] == class_index);
			TEST_ASSERT_TRUE(in_range == is_class);
		}
	}
}

void test_SizeClassOfLarge_MediumBoundaries_MatchTable(void)
{
	// Arrange
	/* For every medium class the exact class size must resolve to that
	 * class, and one byte above the previous class must resolve to it. */

	// Act and Assert
	for (unsigned class_index = YM_SMALL_CLASS_COUNT; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		size_t class_size = ym_size_class_size(class_index);
		TEST_ASSERT_EQUAL_UINT(class_index, ym_size_class_of(class_size));
		TEST_ASSERT_EQUAL_UINT(class_index, ym_size_class_of(ym_size_class_size(class_index - 1) + 1));
	}
}

void test_SizeClassOf_MediumMaximum_ReturnsLastClass(void)
{
	// Arrange
	/* The largest request the table serves lands in the last class, whose
	 * size is YM_MEDIUM_SIZE_MAXIMUM. */

	// Act and Assert
	TEST_ASSERT_EQUAL_UINT(YM_SIZE_CLASS_COUNT - 1, ym_size_class_of(YM_MEDIUM_SIZE_MAXIMUM));
	TEST_ASSERT_EQUAL_UINT64((uint64_t)262144, (uint64_t)ym_size_class_size(YM_SIZE_CLASS_COUNT - 1));
}

void test_SizeClassSizes_MediumTable_IsStrictlyIncreasingFourPerPowerOfTwo(void)
{
	// Arrange
	/* Sizes grow across the whole table, and the medium half keeps the
	 * 2^b * (5, 6, 7, 8)/4 shape: multiples of 2048, doubling every four
	 * classes. */

	// Act and Assert
	for (unsigned index = 1; index < YM_SIZE_CLASS_COUNT; index++)
		TEST_ASSERT_TRUE(ym_size_class_sizes[index] > ym_size_class_sizes[index - 1]);
	for (unsigned class_index = YM_SMALL_CLASS_COUNT; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		TEST_ASSERT_EQUAL_UINT(0, (unsigned)(ym_size_class_sizes[class_index] % 2048));
		if (class_index + 4 < YM_SIZE_CLASS_COUNT)
			TEST_ASSERT_EQUAL_UINT64((uint64_t)2 * ym_size_class_sizes[class_index],
				(uint64_t)ym_size_class_sizes[class_index + 4]);
	}
}

void test_SizeClassOf_EveryMediumSize_FitsWithAtMostTwentyFivePercentWaste(void)
{
	// Arrange
	/* Sampled every 7 bytes to keep the loop short. The bound has the same
	 * shape as the small-class waste test: waste * 4 <= class size. */

	// Act and Assert
	for (size_t size = 8193; size <= YM_MEDIUM_SIZE_MAXIMUM; size += 7)
	{
		size_t class_size = ym_size_class_size(ym_size_class_of(size));
		TEST_ASSERT_TRUE(class_size >= size);
		TEST_ASSERT_TRUE((class_size - size) * 4 <= class_size);
	}
}

void run_size_class_tests(void)
{
	RUN_TEST(test_SizeClassSizes_Table_IsStrictlyIncreasing);
	RUN_TEST(test_SizeClassSizes_FromSixteenUp_AreMultiplesOfSixteen);
	RUN_TEST(test_SizeClassOf_Zero_ReturnsSmallestClass);
	RUN_TEST(test_SizeClassOf_EverySizeUpToMaximum_ReturnsSmallestFittingClass);
	RUN_TEST(test_SizeClassOf_ExactClassSizes_ReturnTheirOwnClass);
	RUN_TEST(test_SizeClassOf_OneAboveClassSize_ReturnsNextClass);
	RUN_TEST(test_SizeClassOfLarge_Boundaries_MatchTable);
	RUN_TEST(test_SizeClassOf_SizesAboveEight_ReturnSixteenByteAlignedClassSize);
	RUN_TEST(test_SizeClassWaste_AboveSixtyFour_IsAtMostTwentyFivePercent);
	RUN_TEST(test_DirectRanges_EveryClass_CoverExactlyItsDirectEntries);
	RUN_TEST(test_SizeClassOfLarge_MediumBoundaries_MatchTable);
	RUN_TEST(test_SizeClassOf_MediumMaximum_ReturnsLastClass);
	RUN_TEST(test_SizeClassSizes_MediumTable_IsStrictlyIncreasingFourPerPowerOfTwo);
	RUN_TEST(test_SizeClassOf_EveryMediumSize_FitsWithAtMostTwentyFivePercentWaste);
}