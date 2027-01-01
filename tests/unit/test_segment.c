#include "unity/unity.h"

#include "segment.h"

#include <stddef.h>
#include <stdint.h>

#include "platform/os.h"

void test_SegmentCreate_Always_IsSegmentAligned(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act
	uintptr_t address = (uintptr_t)segment;

	// Assert
	TEST_ASSERT_EQUAL_UINT64(0, address & (uintptr_t)(YM_SEGMENT_SIZE - 1));

	ym_segment_destroy(segment);
}

void test_SegmentCreate_Header_HasSixtyThreeFreeSlabs(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act
	uint32_t free_slab_count = segment->free_slab_count;
	uint64_t free_slab_mask = segment->free_slab_mask;

	// Assert
	TEST_ASSERT_EQUAL_UINT(63, free_slab_count);
	TEST_ASSERT_EQUAL_UINT64(~(uint64_t)1, free_slab_mask);
	TEST_ASSERT_NULL(segment->next);
	TEST_ASSERT_NULL(segment->slabs[YM_SLABS_PER_SEGMENT - 1].free);

	ym_segment_destroy(segment);
}

void test_SegmentCreate_StoresHeapPointer(void)
{
	// Arrange
	char dummy_heap_storage;
	struct ym_heap_s* dummy_heap = (struct ym_heap_s*)&dummy_heap_storage;

	// Act
	ym_segment_t* segment = ym_segment_create(dummy_heap);
	TEST_ASSERT_NOT_NULL(segment);

	// Assert
	TEST_ASSERT_EQUAL_PTR(dummy_heap, segment->heap);

	ym_segment_destroy(segment);
}

void test_SegmentOf_PointerInsideAnySlab_ReturnsSegment(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	char* segment_start = (char*)segment;
	const void* pointers_in_segment[] = {
		segment_start + ((size_t)1 << YM_SLAB_SHIFT),                        /* start of slab 1 */
		segment_start + ((size_t)32 << YM_SLAB_SHIFT) + (YM_SLAB_SIZE / 2),  /* middle of slab 32 */
		segment_start + ((size_t)63 << YM_SLAB_SHIFT),                       /* start of slab 63 */
		segment_start + YM_SEGMENT_SIZE - 1,                                 /* last byte of the segment */
	};
	const size_t pointer_count = sizeof(pointers_in_segment) / sizeof(pointers_in_segment[0]);

	// Act and Assert
	for (size_t index = 0; index < pointer_count; index++)
		TEST_ASSERT_EQUAL_PTR(segment, ym_segment_of(pointers_in_segment[index]));

	ym_segment_destroy(segment);
}

void test_SlabOf_PointerInsideSlab_ReturnsMatchingMetadata(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	const size_t slab_indices[] = { 1, 2, 63 };
	const size_t slab_index_count = sizeof(slab_indices) / sizeof(slab_indices[0]);

	// Act and Assert
	for (size_t index = 0; index < slab_index_count; index++)
	{
		size_t slab_index = slab_indices[index];
		char* slab_start = ym_segment_slab_start(segment, slab_index);

		TEST_ASSERT_EQUAL_PTR(&segment->slabs[slab_index], ym_slab_of(segment, slab_start));
		TEST_ASSERT_EQUAL_PTR(&segment->slabs[slab_index], ym_slab_of(segment, slab_start + YM_SLAB_SIZE - 1));
	}

	ym_segment_destroy(segment);
}

void test_SegmentTakeSlab_Repeatedly_ReturnsIncreasingIndicesFromOne(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act and Assert
	for (size_t expected_index = 1; expected_index < YM_SLABS_PER_SEGMENT; expected_index++)
	{
		ym_slab_t* slab = ym_segment_take_slab(segment);
		TEST_ASSERT_NOT_NULL(slab);
		TEST_ASSERT_EQUAL_PTR(&segment->slabs[expected_index], slab);
		TEST_ASSERT_EQUAL_UINT((unsigned)(YM_SLABS_PER_SEGMENT - 1 - expected_index), segment->free_slab_count);
	}

	ym_segment_destroy(segment);
}

void test_SegmentTakeSlab_AllTaken_ReturnsNull(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act
	for (size_t index = 0; index < YM_SLABS_PER_SEGMENT - 1; index++)
		TEST_ASSERT_NOT_NULL(ym_segment_take_slab(segment));
	ym_slab_t* extra_slab = ym_segment_take_slab(segment);

	// Assert
	TEST_ASSERT_NULL(extra_slab);
	TEST_ASSERT_EQUAL_UINT(0, segment->free_slab_count);

	ym_segment_destroy(segment);
}

void test_SegmentReturnSlab_ThenTake_ReturnsSameSlab(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* first_slab = ym_segment_take_slab(segment);
	TEST_ASSERT_NOT_NULL(first_slab);
	first_slab->used = 42; /* dirty the metadata so the take proves it zeroes it */

	// Act
	ym_segment_return_slab(first_slab);
	ym_slab_t* returned_slab = ym_segment_take_slab(segment);

	// Assert
	TEST_ASSERT_EQUAL_PTR(first_slab, returned_slab);
	TEST_ASSERT_EQUAL_UINT(0, returned_slab->used);
	TEST_ASSERT_EQUAL_UINT(YM_SLABS_PER_SEGMENT - 2, segment->free_slab_count);

	ym_segment_destroy(segment);
}

void test_SegmentOfSlab_Metadata_ReturnsOwningSegment(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act and Assert
	TEST_ASSERT_EQUAL_PTR(segment, ym_segment_of_slab(&segment->slabs[0]));
	TEST_ASSERT_EQUAL_PTR(segment, ym_segment_of_slab(&segment->slabs[YM_SLABS_PER_SEGMENT - 1]));
	TEST_ASSERT_EQUAL_UINT(0, ym_slab_index_of_metadata(&segment->slabs[0]));
	TEST_ASSERT_EQUAL_UINT((unsigned)(YM_SLABS_PER_SEGMENT - 1), ym_slab_index_of_metadata(&segment->slabs[YM_SLABS_PER_SEGMENT - 1]));

	ym_segment_destroy(segment);
}

void test_SegmentSlabStart_Index_IsSlabAlignedAndWritable(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act
	char* slab_start = ym_segment_slab_start(segment, 1);

	// Assert
	TEST_ASSERT_EQUAL_PTR(slab_start, (char*)segment + ((size_t)1 << YM_SLAB_SHIFT));
	TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)slab_start & (uintptr_t)(YM_SLAB_SIZE - 1));

	slab_start[0] = 'a';
	slab_start[YM_SLAB_SIZE - 1] = 'z';
	TEST_ASSERT_EQUAL_CHAR('a', slab_start[0]);
	TEST_ASSERT_EQUAL_CHAR('z', slab_start[YM_SLAB_SIZE - 1]);

	ym_segment_destroy(segment);
}

void test_SegmentTakeSpan_CountFour_ReturnsHeadAtIndexOneAndClearsFourBits(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act
	ym_slab_t* head = ym_segment_take_span(segment, 4);

	// Assert
	TEST_ASSERT_EQUAL_PTR(&segment->slabs[1], head);
	TEST_ASSERT_EQUAL_UINT(59, segment->free_slab_count);
	TEST_ASSERT_EQUAL_UINT64(~((uint64_t)1 | ((uint64_t)0xF << 1)), segment->free_slab_mask);
	TEST_ASSERT_EQUAL_UINT64((uint64_t)1 << 5, segment->free_slab_mask & ((uint64_t)1 << 5));
	TEST_ASSERT_EQUAL_UINT(4, head->span_slabs);
	TEST_ASSERT_EQUAL_UINT(0, head->head_offset);
	TEST_ASSERT_EQUAL_UINT(1, segment->slabs[2].head_offset);
	TEST_ASSERT_EQUAL_UINT(2, segment->slabs[3].head_offset);
	TEST_ASSERT_EQUAL_UINT(3, segment->slabs[4].head_offset);

	ym_segment_destroy(segment);
}

void test_SlabOf_PointerInSpanFollower_ReturnsHead(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* head = ym_segment_take_span(segment, 3);
	TEST_ASSERT_NOT_NULL(head);
	const void* pointer = ym_segment_slab_start(segment, 3) + 100;

	// Act
	ym_slab_t* slab = ym_slab_of(segment, pointer);

	// Assert
	TEST_ASSERT_EQUAL_PTR(head, slab);

	ym_segment_destroy(segment);
}

void test_SegmentTakeSpan_NoRunLongEnough_ReturnsNull(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	for (size_t index = 0; index < 61; index++)
		TEST_ASSERT_NOT_NULL(ym_segment_take_slab(segment));
	ym_segment_return_slab(&segment->slabs[10]);
	ym_segment_return_slab(&segment->slabs[12]);
	uint32_t free_slab_count_before = segment->free_slab_count;

	// Act
	ym_slab_t* span = ym_segment_take_span(segment, 3);

	// Assert
	TEST_ASSERT_NULL(span);
	TEST_ASSERT_EQUAL_UINT(free_slab_count_before, segment->free_slab_count);

	ym_segment_destroy(segment);
}

void test_SegmentReturnSpan_ThenTakeSpan_ReusesRunAndClearsFollowerOffsets(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* head = ym_segment_take_span(segment, 4);
	TEST_ASSERT_NOT_NULL(head);
	ym_slab_t* single_slab = ym_segment_take_slab(segment);
	TEST_ASSERT_NOT_NULL(single_slab);
	TEST_ASSERT_EQUAL_PTR(&segment->slabs[5], single_slab);

	// Act and Assert
	ym_segment_return_span(head);
	TEST_ASSERT_EQUAL_UINT(62, segment->free_slab_count);
	TEST_ASSERT_EQUAL_UINT(0, segment->slabs[2].head_offset);
	TEST_ASSERT_EQUAL_UINT(0, segment->slabs[3].head_offset);
	TEST_ASSERT_EQUAL_UINT(0, segment->slabs[4].head_offset);

	ym_slab_t* reused_head = ym_segment_take_span(segment, 4);
	TEST_ASSERT_EQUAL_PTR(&segment->slabs[1], reused_head);

	ym_segment_destroy(segment);
}

void test_SegmentCanTakeSpan_RunAvailable_ReturnsOne(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);

	// Act and Assert
	TEST_ASSERT_EQUAL_INT(1, ym_segment_can_take_span(segment, 32));
	TEST_ASSERT_EQUAL_INT(0, ym_segment_can_take_span(segment, 64));

	ym_segment_destroy(segment);
}

void test_SegmentReturnSpan_SetsDirtyBitsAndRetireTime(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* head = ym_segment_take_span(segment, 2);
	TEST_ASSERT_NOT_NULL(head);
	uint64_t time_before_return = ym_os_now_nanoseconds();

	// Act
	ym_segment_return_span(head);

	// Assert: slabs 1 and 2 are dirty and the retirement is timestamped
	TEST_ASSERT_EQUAL_UINT64((uint64_t)0x6, segment->dirty_mask);
	TEST_ASSERT_TRUE_MESSAGE(segment->retire_time >= time_before_return,
		"retire_time is at least the time before the return");

	ym_segment_destroy(segment);
}

void test_SegmentTakeSpan_ClearsDirtyBits(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* head = ym_segment_take_span(segment, 2);
	TEST_ASSERT_NOT_NULL(head);
	ym_segment_return_span(head);
	TEST_ASSERT_EQUAL_UINT64((uint64_t)0x6, segment->dirty_mask);

	// Act
	ym_slab_t* reused = ym_segment_take_span(segment, 2);

	// Assert: the handed-out span is clean again
	TEST_ASSERT_EQUAL_PTR(head, reused);
	TEST_ASSERT_EQUAL_UINT64(0, segment->dirty_mask);

	ym_segment_destroy(segment);
}

void test_SegmentPurge_TwoRuns_DecommitsBothAndClearsMask(void)
{
	// Arrange: dirty runs [1, 2] and [4]; slab 3 stays in use
	ym_segment_t* segment = ym_segment_create(NULL);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* pair_head = ym_segment_take_span(segment, 2);
	TEST_ASSERT_NOT_NULL(pair_head);
	ym_slab_t* middle = ym_segment_take_span(segment, 1);
	TEST_ASSERT_NOT_NULL(middle);
	ym_slab_t* single = ym_segment_take_span(segment, 1);
	TEST_ASSERT_NOT_NULL(single);
	ym_segment_return_span(pair_head);
	ym_segment_return_span(single);
	TEST_ASSERT_EQUAL_UINT64(0x16, segment->dirty_mask);

	// Act
	size_t purged = ym_segment_purge(segment);

	// Assert: both runs went, three slabs in total
	TEST_ASSERT_EQUAL_UINT(3, purged);
	TEST_ASSERT_EQUAL_UINT64(0, segment->dirty_mask);

	/* The purged memory is writable again after a re-take. */
	ym_slab_t* retaken = ym_segment_take_span(segment, 2);
	TEST_ASSERT_EQUAL_PTR(pair_head, retaken);
	char* first_slab = ym_segment_slab_start(segment, 1);
	char* second_slab = ym_segment_slab_start(segment, 2);
	first_slab[0] = 'a';
	second_slab[YM_SLAB_SIZE - 1] = 'z';
	TEST_ASSERT_EQUAL_CHAR('a', first_slab[0]);
	TEST_ASSERT_EQUAL_CHAR('z', second_slab[YM_SLAB_SIZE - 1]);

	ym_segment_destroy(segment);
}

void run_segment_tests(void)
{
	RUN_TEST(test_SegmentCreate_Always_IsSegmentAligned);
	RUN_TEST(test_SegmentCreate_Header_HasSixtyThreeFreeSlabs);
	RUN_TEST(test_SegmentCreate_StoresHeapPointer);
	RUN_TEST(test_SegmentOf_PointerInsideAnySlab_ReturnsSegment);
	RUN_TEST(test_SlabOf_PointerInsideSlab_ReturnsMatchingMetadata);
	RUN_TEST(test_SegmentTakeSlab_Repeatedly_ReturnsIncreasingIndicesFromOne);
	RUN_TEST(test_SegmentTakeSlab_AllTaken_ReturnsNull);
	RUN_TEST(test_SegmentReturnSlab_ThenTake_ReturnsSameSlab);
	RUN_TEST(test_SegmentOfSlab_Metadata_ReturnsOwningSegment);
	RUN_TEST(test_SegmentSlabStart_Index_IsSlabAlignedAndWritable);
	RUN_TEST(test_SegmentTakeSpan_CountFour_ReturnsHeadAtIndexOneAndClearsFourBits);
	RUN_TEST(test_SlabOf_PointerInSpanFollower_ReturnsHead);
	RUN_TEST(test_SegmentTakeSpan_NoRunLongEnough_ReturnsNull);
	RUN_TEST(test_SegmentReturnSpan_ThenTakeSpan_ReusesRunAndClearsFollowerOffsets);
	RUN_TEST(test_SegmentCanTakeSpan_RunAvailable_ReturnsOne);
	RUN_TEST(test_SegmentReturnSpan_SetsDirtyBitsAndRetireTime);
	RUN_TEST(test_SegmentTakeSpan_ClearsDirtyBits);
	RUN_TEST(test_SegmentPurge_TwoRuns_DecommitsBothAndClearsMask);
}