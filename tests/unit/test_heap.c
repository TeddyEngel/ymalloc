#include "unity/unity.h"

#include "heap.h"

#include <stddef.h>
#include <stdint.h>

#include "platform/atomic.h"
#include "segment.h"
#include "size_class.h"
#include "ym_slab.h"

/* Counting destructor for the cache-descriptor retire test. */
static uint32_t destructor_call_count;
static size_t destructor_last_size;

static void counting_destructor(void* object, size_t size)
{
	(void)object;
	destructor_call_count++;
	destructor_last_size = size;
}

static void clear_descriptor(unsigned class_index)
{
	ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
	descriptor->object_size = 0;
	descriptor->link_offset = 0;
	descriptor->constructed_size = 0;
	descriptor->strategy = 0;
	descriptor->in_use = 0;
	descriptor->span_slabs = 0;
	descriptor->constructor = NULL;
	descriptor->destructor = NULL;
}

void test_HeapLibraryInitialize_MediumClasses_HaveSpanSlabs(void)
{
	// Arrange and Act
	ym_heap_library_initialize();

	// Assert: every size class has a descriptor
	for (unsigned class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		const ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
		uint32_t class_size = (uint32_t)ym_size_class_size(class_index);
		TEST_ASSERT_EQUAL_UINT(1, descriptor->in_use);
		TEST_ASSERT_EQUAL_UINT(class_size, descriptor->object_size);
		TEST_ASSERT_EQUAL_UINT(YM_STRATEGY_A, descriptor->strategy);
	}

	// Assert: classes up to 2048 bytes are spans of one slab
	for (unsigned class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		uint32_t class_size = (uint32_t)ym_size_class_size(class_index);
		if (class_size <= YM_SLAB_SIZE / YM_SPAN_MINIMUM_OBJECTS)
			TEST_ASSERT_EQUAL_UINT(1, ym_class_descriptors[class_index].span_slabs);
	}

	// Assert: medium spans hold at least YM_SPAN_MINIMUM_OBJECTS objects, at most 32 slabs
	TEST_ASSERT_EQUAL_UINT(2, ym_class_descriptors[ym_size_class_of(4096)].span_slabs);
	TEST_ASSERT_EQUAL_UINT(4, ym_class_descriptors[ym_size_class_of(8192)].span_slabs);
	TEST_ASSERT_EQUAL_UINT(8, ym_class_descriptors[ym_size_class_of(16384)].span_slabs);
	TEST_ASSERT_EQUAL_UINT(32, ym_class_descriptors[ym_size_class_of(65536)].span_slabs);
	TEST_ASSERT_EQUAL_UINT(32, ym_class_descriptors[ym_size_class_of(262144)].span_slabs);

	// Assert: every span holds at least the minimum objects, unless the
	// 32-slab cap binds first
	for (unsigned class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		uint32_t class_size = (uint32_t)ym_size_class_size(class_index);
		uint32_t span_objects = (uint32_t)(((uint64_t)ym_class_descriptors[class_index].span_slabs * YM_SLAB_SIZE) / class_size);
		uint32_t capped_objects = (uint32_t)(((uint64_t)32 * YM_SLAB_SIZE) / class_size);
		uint32_t minimum_objects = (YM_SPAN_MINIMUM_OBJECTS < capped_objects) ? YM_SPAN_MINIMUM_OBJECTS : capped_objects;
		TEST_ASSERT_TRUE_MESSAGE(span_objects >= minimum_objects, "span holds the minimum objects");
	}
}

void test_HeapNewSlab_MediumClass_ReturnsSpanHeadWithReservedObjects(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	// Act: the 16384-byte class is a span of eight slabs
	ym_slab_t* slab = ym_heap_new_slab(heap, ym_size_class_of(16384));
	TEST_ASSERT_NOT_NULL(slab);

	// Assert
	TEST_ASSERT_EQUAL_UINT(8, slab->span_slabs);
	TEST_ASSERT_EQUAL_UINT(32, slab->reserved); /* 8 * 64 KiB / 16 KiB */

	ym_segment_t* segment = ym_segment_of_slab(slab);
	/* A pointer into the second slab of the span maps back to the head. */
	TEST_ASSERT_EQUAL_PTR(slab, ym_slab_of(segment, slab->start + YM_SLAB_SIZE + 5));

	ym_heap_destroy_for_tests(heap);
}

void test_HeapRetireSlab_MediumSpan_ReturnsEverySlabToSegment(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_segment_t* segment = ym_segment_create(heap);
	TEST_ASSERT_NOT_NULL(segment);
	segment->next = heap->segments;
	heap->segments = segment;
	uint32_t free_slab_count_before = segment->free_slab_count;

	// Act: the 65536-byte class takes a span of thirty-two slabs
	unsigned class_index = ym_size_class_of(65536);
	ym_slab_t* slab = ym_heap_new_slab(heap, class_index);
	TEST_ASSERT_NOT_NULL(slab);
	TEST_ASSERT_EQUAL_UINT(0, slab->used);
	TEST_ASSERT_TRUE(ym_slab_can_retire(slab));

	ym_heap_retire_slab(heap, slab);

	// Assert: the whole span went back
	TEST_ASSERT_EQUAL_UINT(free_slab_count_before, segment->free_slab_count);
	TEST_ASSERT_NULL(heap->queues[class_index].active);

	ym_heap_destroy_for_tests(heap);
}

void test_LibraryInitialize_SmallDescriptors_MatchSizeClasses(void)
{
	// Arrange and Act
	ym_heap_library_initialize();

	// Assert
	for (unsigned class_index = 0; class_index < YM_SMALL_CLASS_COUNT; class_index++)
	{
		const ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
		uint32_t class_size = (uint32_t)ym_size_class_size(class_index);
		TEST_ASSERT_EQUAL_UINT(class_size, descriptor->object_size);
		TEST_ASSERT_EQUAL_UINT(0, descriptor->link_offset);
		TEST_ASSERT_EQUAL_UINT(class_size, descriptor->constructed_size);
		TEST_ASSERT_EQUAL_UINT(YM_STRATEGY_A, descriptor->strategy);
		TEST_ASSERT_EQUAL_UINT(1, descriptor->in_use);
		TEST_ASSERT_NULL(descriptor->constructor);
		TEST_ASSERT_NULL(descriptor->destructor);
	}
}

void test_LibraryInitialize_EmptyHeapDirect_PointsAtEmptySlab(void)
{
	// Arrange and Act
	ym_heap_library_initialize();

	// Assert
	for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
		TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, ym_empty_heap.direct[index]);

	TEST_ASSERT_NULL(ym_empty_slab.free);
	TEST_ASSERT_NULL(ym_empty_slab.local_free);
	TEST_ASSERT_EQUAL_UINT(0, ym_empty_slab.reserved);
	TEST_ASSERT_EQUAL_UINT(0, ym_empty_slab.capacity);
	TEST_ASSERT_NULL(ym_atomic_load_relaxed(&ym_empty_slab.owner));
}

void test_HeapCreate_DirectEntries_PointAtEmptySlab(void)
{
	// Arrange
	ym_heap_library_initialize();

	// Act
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	// Assert
	for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
		TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[index]);
	TEST_ASSERT_NULL(heap->queues[0].active);
	TEST_ASSERT_NULL(heap->queues[0].full);
	TEST_ASSERT_NULL(heap->segments);
	TEST_ASSERT_NULL(heap->last_segment_with_free_slab);
	TEST_ASSERT_NULL(ym_atomic_load_relaxed(&heap->notified_slabs));

	ym_heap_destroy_for_tests(heap);
}

void test_HeapNewSlab_SmallClass_IsActiveHeadAndOwnedByHeap(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	// Act: class 4 is 64 bytes
	ym_slab_t* slab = ym_heap_new_slab(heap, 4);
	TEST_ASSERT_NOT_NULL(slab);

	// Assert
	TEST_ASSERT_EQUAL_PTR(heap, ym_atomic_load_relaxed(&slab->owner));
	TEST_ASSERT_EQUAL_UINT(64, slab->object_size);
	TEST_ASSERT_EQUAL_UINT(0, slab->link_offset);
	TEST_ASSERT_EQUAL_UINT(4, slab->class_index);
	TEST_ASSERT_EQUAL_UINT(YM_STRATEGY_A, slab->strategy);
	TEST_ASSERT_EQUAL_UINT((uint32_t)(YM_SLAB_SIZE / 64), slab->reserved);
	TEST_ASSERT_EQUAL_PTR(slab, heap->queues[4].active);
	TEST_ASSERT_NULL(slab->next);
	TEST_ASSERT_NULL(slab->previous);

	ym_heap_destroy_for_tests(heap);
}

void test_HeapNewSlab_SmallClass_UpdatesDirectEntriesForThatClass(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	// Act: class 4 (64 bytes) owns direct entries 7 and 8; class 5 owns 9 and 10
	ym_slab_t* slab = ym_heap_new_slab(heap, 4);
	TEST_ASSERT_NOT_NULL(slab);

	// Assert
	for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
	{
		if ((unsigned)ym_direct_class[index] == 4)
			TEST_ASSERT_EQUAL_PTR(slab, heap->direct[index]);
		else
			TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[index]);
	}
	TEST_ASSERT_EQUAL_PTR(slab, heap->direct[7]);
	TEST_ASSERT_EQUAL_PTR(slab, heap->direct[8]);
	TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[9]);
	TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[10]);

	ym_heap_destroy_for_tests(heap);
}

void test_HeapNewSlab_LargeClass_DoesNotTouchDirect(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	// Act: class 30 is 6144 bytes, above the direct-table limit
	ym_slab_t* slab = ym_heap_new_slab(heap, 30);
	TEST_ASSERT_NOT_NULL(slab);

	// Assert
	TEST_ASSERT_EQUAL_PTR(slab, heap->queues[30].active);
	for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
		TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[index]);

	ym_heap_destroy_for_tests(heap);
}

void test_HeapNewSlab_SixtyFourSlabs_CreatesSecondSegment(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	// Act: the first 63 slabs fill the first segment
	ym_slab_t* first_slab = ym_heap_new_slab(heap, 0);
	TEST_ASSERT_NOT_NULL(first_slab);
	ym_segment_t* first_segment = ym_segment_of_slab(first_slab);

	for (size_t index = 1; index < YM_SLABS_PER_SEGMENT - 1; index++)
	{
		ym_slab_t* slab = ym_heap_new_slab(heap, 0);
		TEST_ASSERT_NOT_NULL(slab);
		TEST_ASSERT_TRUE(ym_segment_of_slab(slab) == first_segment);
	}

	ym_slab_t* sixty_fourth_slab = ym_heap_new_slab(heap, 0);

	// Assert
	TEST_ASSERT_NOT_NULL(sixty_fourth_slab);
	TEST_ASSERT_TRUE(ym_segment_of_slab(sixty_fourth_slab) != first_segment);
	TEST_ASSERT_EQUAL_UINT(0, first_segment->free_slab_count);

	unsigned segment_count = 0;
	for (ym_segment_t* segment = heap->segments; segment != NULL; segment = segment->next)
		segment_count++;
	TEST_ASSERT_EQUAL_UINT(2, segment_count);

	ym_heap_destroy_for_tests(heap);
}

void test_QueuePushFront_ThreeSlabs_OrderIsLastPushedFirst(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_segment_t* segment = ym_segment_create(heap);
	TEST_ASSERT_NOT_NULL(segment);
	segment->next = heap->segments;
	heap->segments = segment;

	ym_slab_t* first_slab = ym_segment_take_slab(segment);
	ym_slab_t* second_slab = ym_segment_take_slab(segment);
	ym_slab_t* third_slab = ym_segment_take_slab(segment);
	TEST_ASSERT_NOT_NULL(first_slab);
	TEST_ASSERT_NOT_NULL(second_slab);
	TEST_ASSERT_NOT_NULL(third_slab);

	// Act: push third, then second, then first
	ym_heap_queue_push_front(heap, &heap->queues[0].active, third_slab, 0);
	ym_heap_queue_push_front(heap, &heap->queues[0].active, second_slab, 0);
	ym_heap_queue_push_front(heap, &heap->queues[0].active, first_slab, 0);

	// Assert: last pushed is the head, links stay consistent both ways
	TEST_ASSERT_EQUAL_PTR(first_slab, heap->queues[0].active);
	TEST_ASSERT_EQUAL_PTR(second_slab, first_slab->next);
	TEST_ASSERT_EQUAL_PTR(third_slab, second_slab->next);
	TEST_ASSERT_NULL(third_slab->next);
	TEST_ASSERT_EQUAL_PTR(second_slab, third_slab->previous);
	TEST_ASSERT_EQUAL_PTR(first_slab, second_slab->previous);
	TEST_ASSERT_NULL(first_slab->previous);

	/* The active head changed, so the direct entries of class 0 follow. */
	TEST_ASSERT_EQUAL_PTR(first_slab, heap->direct[0]);
	TEST_ASSERT_EQUAL_PTR(first_slab, heap->direct[1]);

	ym_heap_destroy_for_tests(heap);
}

void test_QueueRemove_HeadMiddleTail_KeepsLinksConsistent(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_segment_t* segment = ym_segment_create(heap);
	TEST_ASSERT_NOT_NULL(segment);
	segment->next = heap->segments;
	heap->segments = segment;

	ym_slab_t* first_slab = ym_segment_take_slab(segment);
	ym_slab_t* second_slab = ym_segment_take_slab(segment);
	ym_slab_t* third_slab = ym_segment_take_slab(segment);
	TEST_ASSERT_NOT_NULL(first_slab);
	TEST_ASSERT_NOT_NULL(second_slab);
	TEST_ASSERT_NOT_NULL(third_slab);

	ym_heap_queue_push_front(heap, &heap->queues[1].active, first_slab, 1);
	ym_heap_queue_push_front(heap, &heap->queues[1].active, second_slab, 1);
	ym_heap_queue_push_front(heap, &heap->queues[1].active, third_slab, 1);

	/* The list is third -> second -> first, head first. */

	// Act and Assert: remove the middle slab
	ym_heap_queue_remove(heap, &heap->queues[1].active, second_slab, 1);
	TEST_ASSERT_EQUAL_PTR(third_slab, heap->queues[1].active);
	TEST_ASSERT_EQUAL_PTR(first_slab, third_slab->next);
	TEST_ASSERT_EQUAL_PTR(third_slab, first_slab->previous);
	TEST_ASSERT_NULL(first_slab->next);
	TEST_ASSERT_NULL(second_slab->next);
	TEST_ASSERT_NULL(second_slab->previous);

	// Act and Assert: remove the head
	ym_heap_queue_remove(heap, &heap->queues[1].active, third_slab, 1);
	TEST_ASSERT_EQUAL_PTR(first_slab, heap->queues[1].active);
	TEST_ASSERT_NULL(first_slab->next);
	TEST_ASSERT_NULL(first_slab->previous);
	TEST_ASSERT_NULL(third_slab->next);
	TEST_ASSERT_NULL(third_slab->previous);

	// Act and Assert: remove the tail (last slab)
	ym_heap_queue_remove(heap, &heap->queues[1].active, first_slab, 1);
	TEST_ASSERT_NULL(heap->queues[1].active);
	TEST_ASSERT_NULL(first_slab->next);
	TEST_ASSERT_NULL(first_slab->previous);

	ym_heap_destroy_for_tests(heap);
}

void test_QueueRemove_ActiveHead_UpdatesDirectToNextOrEmpty(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_segment_t* segment = ym_segment_create(heap);
	TEST_ASSERT_NOT_NULL(segment);
	segment->next = heap->segments;
	heap->segments = segment;

	ym_slab_t* first_slab = ym_segment_take_slab(segment);
	ym_slab_t* second_slab = ym_segment_take_slab(segment);
	TEST_ASSERT_NOT_NULL(first_slab);
	TEST_ASSERT_NOT_NULL(second_slab);

	ym_heap_queue_push_front(heap, &heap->queues[4].active, first_slab, 4);
	ym_heap_queue_push_front(heap, &heap->queues[4].active, second_slab, 4);

	// Act: remove the head of the active list
	ym_heap_queue_remove(heap, &heap->queues[4].active, first_slab, 4);

	// Assert: direct entries now point at the next slab
	TEST_ASSERT_EQUAL_PTR(second_slab, heap->direct[7]);
	TEST_ASSERT_EQUAL_PTR(second_slab, heap->direct[8]);

	// Act: remove the last slab
	ym_heap_queue_remove(heap, &heap->queues[4].active, second_slab, 4);

	// Assert: direct entries fall back to the empty slab
	TEST_ASSERT_NULL(heap->queues[4].active);
	TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[7]);
	TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[8]);

	ym_heap_destroy_for_tests(heap);
}

void test_RetireSlab_ReturnsSlabToSegment(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_slab_t* slab = ym_heap_new_slab(heap, 0);
	TEST_ASSERT_NOT_NULL(slab);
	ym_segment_t* segment = ym_segment_of_slab(slab);
	uint32_t free_slab_count_before = segment->free_slab_count;

	// Act
	ym_heap_retire_slab(heap, slab);

	// Assert
	TEST_ASSERT_EQUAL_UINT(free_slab_count_before + 1, segment->free_slab_count);
	TEST_ASSERT_NULL(heap->queues[0].active);
	TEST_ASSERT_EQUAL_UINT(0, slab->in_full);
	TEST_ASSERT_NULL(slab->next);
	TEST_ASSERT_NULL(slab->previous);
	TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[0]);
	TEST_ASSERT_EQUAL_PTR(&ym_empty_slab, heap->direct[1]);

	ym_heap_destroy_for_tests(heap);
}

void test_RetireSlab_WithDestructorDescriptor_CallsDestructorPerCarvedBlock(void)
{
	// Arrange: a cache descriptor at the first cache class index, 64-byte objects
	ym_heap_library_initialize();
	clear_descriptor(YM_CACHE_CLASS_FIRST);

	ym_class_descriptor_t* descriptor = &ym_class_descriptors[YM_CACHE_CLASS_FIRST];
	descriptor->object_size = 64;
	descriptor->link_offset = 0;
	descriptor->constructed_size = 64;
	descriptor->strategy = YM_STRATEGY_A;
	descriptor->in_use = 1;
	descriptor->span_slabs = 1;
	descriptor->destructor = counting_destructor;

	destructor_call_count = 0;
	destructor_last_size = 0;

	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_slab_t* slab = ym_heap_new_slab(heap, YM_CACHE_CLASS_FIRST);
	TEST_ASSERT_NOT_NULL(slab);
	uint32_t carved = ym_slab_carve(slab, NULL, 64);
	TEST_ASSERT_TRUE(carved > 0);
	TEST_ASSERT_EQUAL_UINT(carved, slab->capacity);

	// Act
	ym_heap_retire_slab(heap, slab);

	// Assert: the destructor ran once per carved block, with constructed_size
	TEST_ASSERT_EQUAL_UINT(slab->capacity, destructor_call_count);
	TEST_ASSERT_EQUAL_size_t(64, destructor_last_size);

	/* Leave the shared descriptor table clean for the other tests. */
	clear_descriptor(YM_CACHE_CLASS_FIRST);

	ym_heap_destroy_for_tests(heap);
}

void test_HeapPurge_BeforeDelay_KeepsDirtySlabs(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_segment_t* segment = ym_segment_create(heap);
	TEST_ASSERT_NOT_NULL(segment);
	segment->next = heap->segments;
	heap->segments = segment;
	ym_slab_t* head = ym_segment_take_span(segment, 2);
	TEST_ASSERT_NOT_NULL(head);
	ym_segment_return_span(head);
	/* Simulate a retire already stamped by an earlier purge check. */
	uint64_t retire_time = YM_PURGE_DELAY * 2;
	segment->retire_time = retire_time;

	// Act: one nanosecond before the delay expires
	ym_heap_purge(heap, retire_time + YM_PURGE_DELAY - 1, 0);

	// Assert: the dirty slabs are still resident and the segment stays
	TEST_ASSERT_EQUAL_UINT64((uint64_t)0x6, segment->dirty_mask);
	TEST_ASSERT_EQUAL_PTR(segment, heap->segments);

	ym_heap_destroy_for_tests(heap);
}

void test_HeapPurge_AfterDelay_PurgesDirtySlabs(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_segment_t* segment = ym_segment_create(heap);
	TEST_ASSERT_NOT_NULL(segment);
	segment->next = heap->segments;
	heap->segments = segment;
	ym_slab_t* head = ym_segment_take_span(segment, 2);
	TEST_ASSERT_NOT_NULL(head);
	ym_segment_return_span(head);
	/* Simulate a retire already stamped by an earlier purge check. */
	uint64_t retire_time = YM_PURGE_DELAY * 2;
	segment->retire_time = retire_time;

	// Act: the delay has expired
	ym_heap_purge(heap, retire_time + YM_PURGE_DELAY, 0);

	// Assert: the dirty slabs were decommitted
	TEST_ASSERT_EQUAL_UINT64(0, segment->dirty_mask);
	TEST_ASSERT_EQUAL_PTR(segment, heap->segments);

	ym_heap_destroy_for_tests(heap);
}

void test_HeapPurge_PendingRetire_StampsTimeAndKeepsSlabs(void)
{
	// Arrange
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	ym_segment_t* segment = ym_segment_create(heap);
	TEST_ASSERT_NOT_NULL(segment);
	segment->next = heap->segments;
	heap->segments = segment;
	ym_slab_t* head = ym_segment_take_span(segment, 2);
	TEST_ASSERT_NOT_NULL(head);
	ym_segment_return_span(head);
	TEST_ASSERT_EQUAL_UINT64(0, segment->retire_time);

	const uint64_t check_time = YM_PURGE_DELAY * 2;

	// Act: the first purge check stamps the pending retire
	ym_heap_purge(heap, check_time, 0);

	// Assert: the stamp is set and the slabs stay resident
	TEST_ASSERT_EQUAL_UINT64(check_time, segment->retire_time);
	TEST_ASSERT_EQUAL_UINT64((uint64_t)0x6, segment->dirty_mask);

	// Act: the delay has now expired from the stamp
	ym_heap_purge(heap, check_time + YM_PURGE_DELAY, 0);

	// Assert: the dirty slabs were decommitted
	TEST_ASSERT_EQUAL_UINT64(0, segment->dirty_mask);

	ym_heap_destroy_for_tests(heap);
}

void test_HeapPurge_FourFreeSegments_KeepsTwo(void)
{
	// Arrange: four fully free segments in the heap's list
	ym_heap_library_initialize();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	for (int index = 0; index < 4; index++)
	{
		ym_segment_t* segment = ym_segment_create(heap);
		TEST_ASSERT_NOT_NULL(segment);
		ym_slab_t* head = ym_segment_take_span(segment, 2);
		TEST_ASSERT_NOT_NULL(head);
		ym_segment_return_span(head);
		segment->next = heap->segments;
		heap->segments = segment;
	}

	// Act
	ym_heap_purge(heap, 0, 1);

	// Assert: only YM_SEGMENT_CACHE fully free segments remain
	unsigned segment_count = 0;
	for (ym_segment_t* segment = heap->segments; segment != NULL; segment = segment->next)
		segment_count++;
	TEST_ASSERT_EQUAL_UINT(YM_SEGMENT_CACHE, segment_count);

	ym_heap_destroy_for_tests(heap);
}

void run_heap_tests(void)
{
	RUN_TEST(test_LibraryInitialize_SmallDescriptors_MatchSizeClasses);
	RUN_TEST(test_LibraryInitialize_EmptyHeapDirect_PointsAtEmptySlab);
	RUN_TEST(test_HeapCreate_DirectEntries_PointAtEmptySlab);
	RUN_TEST(test_HeapNewSlab_SmallClass_IsActiveHeadAndOwnedByHeap);
	RUN_TEST(test_HeapNewSlab_SmallClass_UpdatesDirectEntriesForThatClass);
	RUN_TEST(test_HeapNewSlab_LargeClass_DoesNotTouchDirect);
	RUN_TEST(test_HeapNewSlab_SixtyFourSlabs_CreatesSecondSegment);
	RUN_TEST(test_QueuePushFront_ThreeSlabs_OrderIsLastPushedFirst);
	RUN_TEST(test_QueueRemove_HeadMiddleTail_KeepsLinksConsistent);
	RUN_TEST(test_QueueRemove_ActiveHead_UpdatesDirectToNextOrEmpty);
	RUN_TEST(test_RetireSlab_ReturnsSlabToSegment);
	RUN_TEST(test_RetireSlab_WithDestructorDescriptor_CallsDestructorPerCarvedBlock);
	RUN_TEST(test_HeapLibraryInitialize_MediumClasses_HaveSpanSlabs);
	RUN_TEST(test_HeapNewSlab_MediumClass_ReturnsSpanHeadWithReservedObjects);
	RUN_TEST(test_HeapRetireSlab_MediumSpan_ReturnsEverySlabToSegment);
	RUN_TEST(test_HeapPurge_BeforeDelay_KeepsDirtySlabs);
	RUN_TEST(test_HeapPurge_AfterDelay_PurgesDirtySlabs);
	RUN_TEST(test_HeapPurge_PendingRetire_StampsTimeAndKeepsSlabs);
	RUN_TEST(test_HeapPurge_FourFreeSegments_KeepsTwo);
}