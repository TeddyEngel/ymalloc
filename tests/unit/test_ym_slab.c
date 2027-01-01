#include "unity/unity.h"

#include "platform/atomic.h"
#include "platform/os.h"
#include "ym_slab.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Owner-thread slab operations (docs/DESIGN.md sections 3.2, 3.3 and 6.4
 * step 3). Every test takes a slab from a fresh segment with a dummy heap
 * and destroys the segment at the end. Tests use ym_os_page_size() where the
 * behaviour itself depends on the page size. */

static char dummy_heap_storage;
static struct ym_heap_s* const dummy_heap = (struct ym_heap_s*)&dummy_heap_storage;

/* Creates a segment with the dummy heap and takes its first free slab, which
 * ym_segment_take_slab leaves zeroed. The caller initialises the slab and
 * destroys the segment. Returns NULL when the OS refuses the segment. */
static ym_slab_t* fixture_take_slab(ym_segment_t** segment_out)
{
	ym_segment_t* segment = ym_segment_create(dummy_heap);
	if (segment == NULL)
		return NULL;

	ym_slab_t* slab = ym_segment_take_slab(segment);
	if (slab == NULL)
	{
		ym_segment_destroy(segment);
		return NULL;
	}

	*segment_out = segment;
	return slab;
}

static uint32_t constructor_call_count;
static size_t last_constructor_size;

static void counting_constructor(void* object, size_t size)
{
	(void)object;
	constructor_call_count++;
	last_constructor_size = size;
}

static void marker_constructor(void* object, size_t size)
{
	unsigned char* bytes = (unsigned char*)object;
	for (size_t index = 0; index < size; index++)
		bytes[index] = 0xAB;
}

void test_SlabInitialize_SixtyFourByteObjects_ReservesSlabSizeDividedBySize(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);

	// Act
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 7, YM_STRATEGY_A);

	// Assert
	size_t slab_index = ym_slab_index_of_metadata(slab);
	TEST_ASSERT_EQUAL_PTR(ym_segment_slab_start(segment, slab_index), slab->start);
	TEST_ASSERT_EQUAL_UINT(YM_SLAB_SIZE / 64, slab->reserved);
	TEST_ASSERT_EQUAL_UINT(0, slab->capacity);
	TEST_ASSERT_NULL(slab->free);
	TEST_ASSERT_NULL(slab->local_free);
	TEST_ASSERT_EQUAL_UINT(0, slab->used);
	TEST_ASSERT_EQUAL_UINT(64, slab->object_size);
	TEST_ASSERT_EQUAL_UINT(0, slab->link_offset);
	TEST_ASSERT_EQUAL_UINT16(7, slab->class_index);
	TEST_ASSERT_EQUAL_UINT8(YM_STRATEGY_A, slab->strategy);
	TEST_ASSERT_EQUAL_UINT64(0, ym_atomic_load_relaxed(&slab->remote_free));
	TEST_ASSERT_TRUE(ym_slab_is_unused(slab));
	TEST_ASSERT_FALSE(ym_slab_is_fully_carved(slab));

	ym_segment_destroy(segment);
}

void test_SlabInitialize_Owner_IsReadable(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);

	// Act
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);
	struct ym_heap_s* owner = ym_atomic_load_acquire(&slab->owner);

	// Assert
	TEST_ASSERT_EQUAL_PTR(dummy_heap, owner);

	ym_segment_destroy(segment);
}

void test_SlabCarve_SixtyFourByteObjects_CarvesOnePageWorth(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);
	uint32_t expected_carved = (uint32_t)(ym_os_page_size() / 64);

	// Act
	uint32_t carved = ym_slab_carve(slab, NULL, 0);

	// Assert
	TEST_ASSERT_EQUAL_UINT(expected_carved, carved);
	TEST_ASSERT_EQUAL_UINT(expected_carved, slab->capacity);
	TEST_ASSERT_NOT_NULL(slab->free);

	ym_segment_destroy(segment);
}

void test_SlabCarve_ObjectLargerThanPage_CarvesMinimumBlocks(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 32768, 0, 0, YM_STRATEGY_A);
	TEST_ASSERT_EQUAL_UINT(2, slab->reserved); /* two 32 KiB objects fit in a 64 KiB slab */

	// Act
	uint32_t carved = ym_slab_carve(slab, NULL, 0);

	// Assert
	/* The object is larger than a page, so blocks_per_page would be 0 and the
	 * minimum applies; reserved clamps it to 2. */
	TEST_ASSERT_EQUAL_UINT(2, carved);
	TEST_ASSERT_EQUAL_UINT(2, slab->capacity);
	TEST_ASSERT_NOT_NULL(slab->free);
	TEST_ASSERT_TRUE(ym_slab_is_fully_carved(slab));

	ym_segment_destroy(segment);
}

void test_SlabCarve_ThirtyTwoKibObjectsInSpan_CarvesAtMostMaximumBytes(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(dummy_heap);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* slab = ym_segment_take_span(segment, 8);
	TEST_ASSERT_NOT_NULL(slab);
	ym_slab_initialize(slab, segment, dummy_heap, 32768, 0, 0, YM_STRATEGY_A);
	TEST_ASSERT_EQUAL_UINT(16, slab->reserved);

	// Act
	uint32_t carved = ym_slab_carve(slab, NULL, 0);

	// Assert: YM_CARVE_MAXIMUM_BYTES / 32768 blocks, below the 8-block minimum
	TEST_ASSERT_EQUAL_UINT(YM_CARVE_MAXIMUM_BYTES / 32768, carved);
	TEST_ASSERT_TRUE(carved < YM_CARVE_MINIMUM_BLOCKS);

	ym_segment_destroy(segment);
}

void test_SlabCarve_QuarterMebibyteObjectsInSpan_CarvesOneBlock(void)
{
	// Arrange
	ym_segment_t* segment = ym_segment_create(dummy_heap);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_t* slab = ym_segment_take_span(segment, 32);
	TEST_ASSERT_NOT_NULL(slab);
	ym_slab_initialize(slab, segment, dummy_heap, 262144, 0, 0, YM_STRATEGY_A);
	TEST_ASSERT_EQUAL_UINT(8, slab->reserved);

	// Act
	uint32_t carved = ym_slab_carve(slab, NULL, 0);

	// Assert: a block bigger than YM_CARVE_MAXIMUM_BYTES still carves one
	TEST_ASSERT_EQUAL_UINT(1, carved);

	ym_segment_destroy(segment);
}

void test_SlabCarve_HalfPageObjects_CarvesMinimumBlocks(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	uint32_t object_size = (uint32_t)(ym_os_page_size() / 2);
	ym_slab_initialize(slab, segment, dummy_heap, object_size, 0, 0, YM_STRATEGY_A);
	uint32_t expected_carved = (YM_CARVE_MINIMUM_BLOCKS < slab->reserved) ? YM_CARVE_MINIMUM_BLOCKS : slab->reserved;

	// Act
	uint32_t carved = ym_slab_carve(slab, NULL, 0);

	// Assert
	/* page_size / object_size is 2, but the carve raises it to the minimum so
	 * big classes do not take the slow path every couple of allocations. */
	TEST_ASSERT_EQUAL_UINT(expected_carved, carved);
	TEST_ASSERT_EQUAL_UINT(expected_carved, slab->capacity);
	TEST_ASSERT_NOT_NULL(slab->free);

	ym_segment_destroy(segment);
}

void test_SlabCarve_RepeatedUntilFull_CarvesExactlyReserved(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);

	// Act
	uint32_t total_carved = 0;
	for (;;)
	{
		while (ym_slab_pop(slab) != NULL)
			;
		uint32_t carved = ym_slab_carve(slab, NULL, 0);
		total_carved += carved;
		if (carved == 0)
			break;
	}

	// Assert
	TEST_ASSERT_EQUAL_UINT(YM_SLAB_SIZE / 64, total_carved);
	TEST_ASSERT_EQUAL_UINT(YM_SLAB_SIZE / 64, slab->capacity);
	TEST_ASSERT_TRUE(ym_slab_is_fully_carved(slab));

	ym_segment_destroy(segment);
}

void test_SlabPop_AfterCarve_ReturnsIncreasingAddressesInsideSlab(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	// Act and Assert
	char* slab_start = slab->start;
	void* previous_object = NULL;
	uint32_t popped_count = 0;
	void* object;
	while ((object = ym_slab_pop(slab)) != NULL)
	{
		uintptr_t offset = (uintptr_t)object - (uintptr_t)slab_start;
		TEST_ASSERT_TRUE(offset < YM_SLAB_SIZE);
		TEST_ASSERT_EQUAL_UINT64(0, offset % slab->object_size);
		if (previous_object != NULL)
			TEST_ASSERT_TRUE((uintptr_t)object > (uintptr_t)previous_object);
		previous_object = object;
		popped_count++;
	}
	TEST_ASSERT(popped_count > 0);

	ym_segment_destroy(segment);
}

void test_SlabPop_Empty_ReturnsNull(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);

	// Act
	void* object = ym_slab_pop(slab);

	// Assert
	TEST_ASSERT_NULL(object);
	TEST_ASSERT_EQUAL_UINT(0, slab->used);

	/* Same after the free list has been carved and fully popped. */
	ym_slab_carve(slab, NULL, 0);
	while (ym_slab_pop(slab) != NULL)
		;
	TEST_ASSERT_NULL(ym_slab_pop(slab));
	TEST_ASSERT_EQUAL_UINT(slab->capacity, slab->used);

	ym_segment_destroy(segment);
}

void test_SlabPushLocal_ThenCollectLocal_BlockIsPoppedAgain(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	/* Pop every block into an array, keeping two for the reuse check. */
	void* objects[YM_SLAB_SIZE / 64];
	uint32_t popped_count = 0;
	void* object;
	while ((object = ym_slab_pop(slab)) != NULL && popped_count < YM_SLAB_SIZE / 64)
		objects[popped_count++] = object;
	TEST_ASSERT(popped_count >= 2);
	TEST_ASSERT_NULL(slab->free);
	TEST_ASSERT_EQUAL_UINT(popped_count, slab->used);

	void* first_object = objects[0];
	void* second_object = objects[1];

	// Act: push two blocks back (LIFO), then collect into the empty free list.
	ym_slab_push_local(slab, first_object);
	ym_slab_push_local(slab, second_object);
	TEST_ASSERT_EQUAL_UINT(popped_count - 2, slab->used);

	int collected = ym_slab_collect_local(slab);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, collected);
	TEST_ASSERT_NOT_NULL(slab->free);
	TEST_ASSERT_NULL(slab->local_free);
	TEST_ASSERT_EQUAL_PTR(second_object, ym_slab_pop(slab));
	TEST_ASSERT_EQUAL_PTR(first_object, ym_slab_pop(slab));
	TEST_ASSERT_EQUAL_UINT(popped_count, slab->used);

	/* Handing every block back returns used to zero. */
	for (uint32_t index = 0; index < popped_count; index++)
		ym_slab_push_local(slab, objects[index]);
	TEST_ASSERT_EQUAL_UINT(0, slab->used);
	TEST_ASSERT_TRUE(ym_slab_is_unused(slab));

	ym_segment_destroy(segment);
}

void test_SlabCollectLocal_FreeNotEmpty_LeavesLocalFreeAlone(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	void* popped_object = ym_slab_pop(slab);
	TEST_ASSERT_NOT_NULL(popped_object);
	ym_block_t* free_head = slab->free;
	TEST_ASSERT_NOT_NULL(free_head);

	// Act
	ym_slab_push_local(slab, popped_object);
	int collected = ym_slab_collect_local(slab);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, collected);                        /* free is non-empty already */
	TEST_ASSERT_EQUAL_PTR(free_head, slab->free);               /* free list untouched */
	TEST_ASSERT_EQUAL_PTR(popped_object, slab->local_free);     /* local_free stays for later */
	TEST_ASSERT_EQUAL_UINT(0, slab->used);

	ym_segment_destroy(segment);
}

void test_SlabCarve_WithConstructor_CallsConstructorOncePerBlock(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);
	constructor_call_count = 0;
	last_constructor_size = 0;
	uint32_t expected_carved = (uint32_t)(ym_os_page_size() / 64);

	// Act
	uint32_t carved = ym_slab_carve(slab, counting_constructor, 32);

	// Assert
	TEST_ASSERT_EQUAL_UINT(expected_carved, carved);
	TEST_ASSERT_EQUAL_UINT32(expected_carved, constructor_call_count);
	TEST_ASSERT_EQUAL_UINT64(32, (uint64_t)last_constructor_size);

	ym_segment_destroy(segment);
}

void test_BlockNext_WithLinkOffset_DoesNotTouchFirstBytes(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	/* 72-byte objects with the free-list link at offset 64: the first 64 bytes
	 * are constructed state the link must never touch. */
	ym_slab_initialize(slab, segment, dummy_heap, 72, 64, 0, YM_STRATEGY_A);

	uint32_t carved = ym_slab_carve(slab, marker_constructor, 64);
	TEST_ASSERT(carved > 0);

	void* objects[YM_SLAB_SIZE / 72];
	uint32_t object_count = 0;
	void* object;
	while ((object = ym_slab_pop(slab)) != NULL && object_count < YM_SLAB_SIZE / 72)
	{
		objects[object_count++] = object;
		for (size_t index = 0; index < 64; index++)
			TEST_ASSERT_EQUAL_UINT8(0xAB, ((unsigned char*)object)[index]);
	}
	TEST_ASSERT_EQUAL_UINT(carved, object_count);

	// Act: push three blocks back, collect them onto the free list, pop again.
	void* first_object = objects[0];
	void* second_object = objects[1];
	void* third_object = objects[2];
	ym_slab_push_local(slab, first_object);
	ym_slab_push_local(slab, second_object);
	ym_slab_push_local(slab, third_object);
	int collected = ym_slab_collect_local(slab);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, collected);
	TEST_ASSERT_EQUAL_PTR(third_object, ym_slab_pop(slab));
	TEST_ASSERT_EQUAL_PTR(second_object, ym_slab_pop(slab));
	void* last_object = ym_slab_pop(slab);
	TEST_ASSERT_EQUAL_PTR(first_object, last_object);
	for (size_t index = 0; index < 64; index++)
		TEST_ASSERT_EQUAL_UINT8(0xAB, ((unsigned char*)last_object)[index]);

	ym_segment_destroy(segment);
}

void test_SlabRefill_EmptyAndFullyCarved_ReturnsZero(void)
{
	// Arrange: carve the slab completely and pop everything back out.
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 64, 0, 0, YM_STRATEGY_A);

	uint32_t total_carved = 0;
	for (;;)
	{
		while (ym_slab_pop(slab) != NULL)
			;
		uint32_t carved = ym_slab_carve(slab, NULL, 0);
		if (carved == 0)
			break;
		total_carved += carved;
	}
	TEST_ASSERT_EQUAL_UINT(YM_SLAB_SIZE / 64, total_carved);
	TEST_ASSERT_TRUE(ym_slab_is_fully_carved(slab));
	TEST_ASSERT_NULL(slab->free);
	TEST_ASSERT_NULL(slab->local_free);

	// Act
	int refilled = ym_slab_refill(slab, NULL, 0);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, refilled);
	TEST_ASSERT_NULL(slab->free);

	ym_segment_destroy(segment);
}

void test_SlabPopAll_EveryBlockDistinct(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	TEST_ASSERT_EQUAL_UINT(YM_SLAB_SIZE / 16, slab->reserved);

	unsigned char seen[YM_SLAB_SIZE / 16];
	memset(seen, 0, sizeof(seen));

	// Act
	uint32_t popped_count = 0;
	for (;;)
	{
		void* object;
		while ((object = ym_slab_pop(slab)) != NULL)
		{
			size_t slot = (size_t)((char*)object - slab->start) / 16;
			if (seen[slot] != 0)
				TEST_FAIL_MESSAGE("popped a block twice");
			seen[slot] = 1;
			popped_count++;
		}
		if (ym_slab_carve(slab, NULL, 0) == 0)
			break;
	}

	// Assert
	TEST_ASSERT_EQUAL_UINT(YM_SLAB_SIZE / 16, popped_count);

	ym_segment_destroy(segment);
}

/* Remote free and notify-state operations (docs/DESIGN.md sections 6.1, 6.3
 * and 6.4). Every test takes a slab from a fresh segment with the dummy heap
 * and destroys the segment at the end. */

/* Carves the whole slab and pops every block into objects, returning the
 * number popped. The slab is left fully carved with empty free lists. */
static uint32_t fixture_carve_and_pop_all(ym_slab_t* slab, void** objects)
{
	uint32_t popped_count = 0;
	while (ym_slab_carve(slab, NULL, 0) > 0)
	{
		void* object;
		while ((object = ym_slab_pop(slab)) != NULL)
			objects[popped_count++] = object;
	}
	return popped_count;
}

/* Carves the slab and pops exactly requested_count blocks into objects.
 * The remaining carved blocks stay on the free list. */
static void fixture_carve_and_pop(ym_slab_t* slab, void** objects, uint32_t requested_count)
{
	uint32_t popped_count = 0;
	while (popped_count < requested_count)
	{
		void* object = ym_slab_pop(slab);
		if (object == NULL)
		{
			TEST_ASSERT_TRUE(ym_slab_carve(slab, NULL, 0) > 0);
			continue;
		}
		objects[popped_count++] = object;
	}
}

/* Links block_indices[0] through block_indices[count - 1] into one chain
 * through link_offset and returns the first and last blocks. */
static ym_block_t* fixture_link_chain(const ym_slab_t* slab, void** objects, uint32_t count, ym_block_t** first_out, ym_block_t** last_out)
{
	ym_block_t* first = (ym_block_t*)objects[0];
	ym_block_t* last = first;
	for (uint32_t index = 1; index < count; index++)
	{
		ym_block_t* next = (ym_block_t*)objects[index];
		ym_block_set_next(slab, last, next);
		last = next;
	}
	ym_block_set_next(slab, last, NULL);
	*first_out = first;
	*last_out = last;
	return first;
}

void test_RemotePush_SingleBlock_CollectRemoteReturnsItAndDecrementsUsed(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	void* objects[4];
	fixture_carve_and_pop(slab, objects, 1);
	void* object = objects[0];
	TEST_ASSERT_EQUAL_UINT(1, slab->used);

	// Act: push the single block back through the remote path.
	ym_block_set_next(slab, (ym_block_t*)object, NULL);
	int must_notify = ym_slab_remote_push(slab, (ym_block_t*)object, (ym_block_t*)object, 1);

	// Assert: the push does not touch used, the collect does.
	TEST_ASSERT_EQUAL_INT(0, must_notify); /* the state was NONE */
	TEST_ASSERT_EQUAL_UINT(1, slab->used);

	uint32_t collected = ym_slab_collect_remote(slab);
	TEST_ASSERT_EQUAL_UINT(1, collected);
	TEST_ASSERT_EQUAL_UINT(0, slab->used);
	TEST_ASSERT_EQUAL_PTR(object, slab->local_free);
	TEST_ASSERT_NULL(ym_block_next(slab, slab->local_free));

	ym_segment_destroy(segment);
}

void test_RemotePush_ChainOfThree_CollectRemoteReturnsThree(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	void* objects[4];
	fixture_carve_and_pop(slab, objects, 3);
	TEST_ASSERT_EQUAL_UINT(3, slab->used);

	ym_block_t* first = NULL;
	ym_block_t* last = NULL;
	fixture_link_chain(slab, objects, 3, &first, &last);

	// Act
	int must_notify = ym_slab_remote_push(slab, first, last, 3);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, must_notify);

	uint32_t collected = ym_slab_collect_remote(slab);
	TEST_ASSERT_EQUAL_UINT(3, collected);
	TEST_ASSERT_EQUAL_UINT(0, slab->used);
	TEST_ASSERT_EQUAL_PTR(first, slab->local_free);
	TEST_ASSERT_EQUAL_PTR(ym_block_next(slab, first), objects[1]);
	TEST_ASSERT_EQUAL_PTR(ym_block_next(slab, (ym_block_t*)objects[1]), objects[2]);
	TEST_ASSERT_NULL(ym_block_next(slab, (ym_block_t*)objects[2]));

	ym_segment_destroy(segment);
}

void test_RemotePush_TwoPushes_CollectRemoteReturnsBoth(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	void* objects[6];
	fixture_carve_and_pop(slab, objects, 5);
	TEST_ASSERT_EQUAL_UINT(5, slab->used);

	ym_block_t* first_small = NULL;
	ym_block_t* last_small = NULL;
	fixture_link_chain(slab, objects, 2, &first_small, &last_small);
	ym_block_t* first_big = NULL;
	ym_block_t* last_big = NULL;

	// Act: two separate pushes; the second prepend lands on top of the first.
	TEST_ASSERT_EQUAL_INT(0, ym_slab_remote_push(slab, first_small, last_small, 2));

	void* big_objects[4];
	memcpy(big_objects, objects + 2, 3 * sizeof(void*));
	fixture_link_chain(slab, big_objects, 3, &first_big, &last_big);
	TEST_ASSERT_EQUAL_INT(0, ym_slab_remote_push(slab, first_big, last_big, 3));

	uint32_t collected = ym_slab_collect_remote(slab);

	// Assert: both chains come back, newest first.
	TEST_ASSERT_EQUAL_UINT(5, collected);
	TEST_ASSERT_EQUAL_UINT(0, slab->used);
	TEST_ASSERT_EQUAL_PTR(first_big, slab->local_free);
	TEST_ASSERT_EQUAL_PTR(ym_block_next(slab, slab->local_free), objects[3]);
	TEST_ASSERT_EQUAL_PTR(ym_block_next(slab, (ym_block_t*)objects[3]), objects[4]);
	TEST_ASSERT_EQUAL_PTR(ym_block_next(slab, (ym_block_t*)objects[4]), objects[0]);
	TEST_ASSERT_EQUAL_PTR(ym_block_next(slab, (ym_block_t*)objects[0]), objects[1]);
	TEST_ASSERT_NULL(ym_block_next(slab, (ym_block_t*)objects[1]));

	ym_segment_destroy(segment);
}

void test_RemotePush_StateNone_ReturnsZero(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	void* objects[2];
	fixture_carve_and_pop(slab, objects, 1);
	ym_block_set_next(slab, (ym_block_t*)objects[0], NULL);

	// Act
	int must_notify = ym_slab_remote_push(slab, (ym_block_t*)objects[0], (ym_block_t*)objects[0], 1);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, must_notify);
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NONE, ym_slab_notify_state(slab));

	ym_segment_destroy(segment);
}

void test_TryWatch_EmptyRemote_ReturnsOneAndStateIsWatch(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);

	// Act
	int watched = ym_slab_try_watch(slab);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, watched);
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_WATCH, ym_slab_notify_state(slab));

	ym_segment_destroy(segment);
}

void test_TryWatch_PendingBlocks_ReturnsZero(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);

	void* objects[2];
	fixture_carve_and_pop(slab, objects, 1);
	ym_block_set_next(slab, (ym_block_t*)objects[0], NULL);
	TEST_ASSERT_EQUAL_INT(0, ym_slab_remote_push(slab, (ym_block_t*)objects[0], (ym_block_t*)objects[0], 1));

	// Act
	int watched = ym_slab_try_watch(slab);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, watched);
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NONE, ym_slab_notify_state(slab));

	ym_segment_destroy(segment);
}

void test_RemotePush_WhileWatched_ReturnsOneAndStateNotified(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_try_watch(slab));

	void* objects[2];
	fixture_carve_and_pop(slab, objects, 1);
	ym_block_set_next(slab, (ym_block_t*)objects[0], NULL);

	// Act
	int must_notify = ym_slab_remote_push(slab, (ym_block_t*)objects[0], (ym_block_t*)objects[0], 1);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, must_notify);
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));

	ym_segment_destroy(segment);
}

void test_ClearNotified_AfterNotified_StateNoneAndBlocksKept(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_try_watch(slab));

	void* objects[2];
	fixture_carve_and_pop(slab, objects, 1);
	ym_block_set_next(slab, (ym_block_t*)objects[0], NULL);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_remote_push(slab, (ym_block_t*)objects[0], (ym_block_t*)objects[0], 1));
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));

	// Act
	ym_slab_clear_notified(slab);

	// Assert: the state is NONE again and the pushed block survived.
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NONE, ym_slab_notify_state(slab));
	TEST_ASSERT_EQUAL_UINT(1, ym_slab_collect_remote(slab));
	TEST_ASSERT_EQUAL_PTR(objects[0], slab->local_free);

	ym_segment_destroy(segment);
}

void test_RemotePushWhileWatched_StateStaysNotifiedUntilCleared(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_try_watch(slab));

	void* objects[2];
	fixture_carve_and_pop(slab, objects, 1);
	ym_block_set_next(slab, (ym_block_t*)objects[0], NULL);

	// Act: a remote push while watched must leave the sticky NOTIFIED state.
	TEST_ASSERT_EQUAL_INT(1, ym_slab_remote_push(slab, (ym_block_t*)objects[0], (ym_block_t*)objects[0], 1));
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));

	// Act: collecting the blocks must not clear the state; the slab may not
	// be re-watched while it is still linked in the owner's notified list.
	TEST_ASSERT_EQUAL_UINT(1, ym_slab_collect_remote(slab));
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));
	TEST_ASSERT_EQUAL_INT(0, ym_slab_try_watch(slab));

	// Act: only the owner's drain clears the state.
	ym_slab_clear_notified(slab);

	// Assert
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NONE, ym_slab_notify_state(slab));
	TEST_ASSERT_EQUAL_INT(1, ym_slab_try_watch(slab));

	ym_segment_destroy(segment);
}

void test_Unwatch_WhenWatched_StateNone(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_try_watch(slab));

	// Act
	ym_slab_unwatch(slab);

	// Assert
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NONE, ym_slab_notify_state(slab));
	TEST_ASSERT_EQUAL_UINT64(0, ym_atomic_load_relaxed(&slab->remote_free));

	ym_segment_destroy(segment);
}

void test_Unwatch_WhenNotified_LeavesNotified(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_try_watch(slab));

	void* objects[2];
	fixture_carve_and_pop(slab, objects, 1);
	ym_block_set_next(slab, (ym_block_t*)objects[0], NULL);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_remote_push(slab, (ym_block_t*)objects[0], (ym_block_t*)objects[0], 1));
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));

	// Act
	ym_slab_unwatch(slab);

	// Assert
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));

	ym_segment_destroy(segment);
}

void test_CollectRemote_KeepsStateBits(void)
{
	// Arrange
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);
	ym_slab_carve(slab, NULL, 0);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_try_watch(slab));

	void* objects[2];
	fixture_carve_and_pop(slab, objects, 1);
	ym_block_set_next(slab, (ym_block_t*)objects[0], NULL);
	TEST_ASSERT_EQUAL_INT(1, ym_slab_remote_push(slab, (ym_block_t*)objects[0], (ym_block_t*)objects[0], 1));
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));

	// Act
	uint32_t collected = ym_slab_collect_remote(slab);

	// Assert: the collect takes the blocks but keeps the NOTIFIED state.
	TEST_ASSERT_EQUAL_UINT(1, collected);
	TEST_ASSERT_EQUAL_UINT(YM_NOTIFY_NOTIFIED, ym_slab_notify_state(slab));

	ym_segment_destroy(segment);
}

void test_Collect_RemoteAndLocal_FreeListHasAll(void)
{
	// Arrange: free list empty, two blocks remote, one block local.
	ym_segment_t* segment = NULL;
	ym_slab_t* slab = fixture_take_slab(&segment);
	TEST_ASSERT_NOT_NULL(segment);
	ym_slab_initialize(slab, segment, dummy_heap, 16, 0, 0, YM_STRATEGY_A);

	void* objects[YM_SLAB_SIZE / 16];
	uint32_t popped_count = fixture_carve_and_pop_all(slab, objects);
	TEST_ASSERT_EQUAL_UINT(YM_SLAB_SIZE / 16, popped_count);
	TEST_ASSERT_NULL(slab->free);
	TEST_ASSERT_NULL(slab->local_free);

	ym_slab_push_local(slab, objects[0]);

	ym_block_t* first = NULL;
	ym_block_t* last = NULL;
	fixture_link_chain(slab, objects + 1, 2, &first, &last);
	TEST_ASSERT_EQUAL_INT(0, ym_slab_remote_push(slab, first, last, 2));

	// Act
	int has_free = ym_slab_collect(slab);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, has_free);
	TEST_ASSERT_NOT_NULL(slab->free);
	TEST_ASSERT_NULL(slab->local_free);

	void* seen[3];
	uint32_t popped = 0;
	void* object;
	while ((object = ym_slab_pop(slab)) != NULL && popped < 3)
		seen[popped++] = object;
	TEST_ASSERT_EQUAL_UINT(3, popped);
	TEST_ASSERT_NULL(slab->free);

	/* The remote chain was appended after the local block: obj1, obj2, obj0. */
	TEST_ASSERT_EQUAL_PTR(objects[1], seen[0]);
	TEST_ASSERT_EQUAL_PTR(objects[2], seen[1]);
	TEST_ASSERT_EQUAL_PTR(objects[0], seen[2]);

	ym_segment_destroy(segment);
}

void run_ym_slab_tests(void)
{
	RUN_TEST(test_SlabInitialize_SixtyFourByteObjects_ReservesSlabSizeDividedBySize);
	RUN_TEST(test_SlabInitialize_Owner_IsReadable);
	RUN_TEST(test_SlabCarve_SixtyFourByteObjects_CarvesOnePageWorth);
	RUN_TEST(test_SlabCarve_ObjectLargerThanPage_CarvesMinimumBlocks);
	RUN_TEST(test_SlabCarve_HalfPageObjects_CarvesMinimumBlocks);
	RUN_TEST(test_SlabCarve_ThirtyTwoKibObjectsInSpan_CarvesAtMostMaximumBytes);
	RUN_TEST(test_SlabCarve_QuarterMebibyteObjectsInSpan_CarvesOneBlock);
	RUN_TEST(test_SlabCarve_RepeatedUntilFull_CarvesExactlyReserved);
	RUN_TEST(test_SlabPop_AfterCarve_ReturnsIncreasingAddressesInsideSlab);
	RUN_TEST(test_SlabPop_Empty_ReturnsNull);
	RUN_TEST(test_SlabPushLocal_ThenCollectLocal_BlockIsPoppedAgain);
	RUN_TEST(test_SlabCollectLocal_FreeNotEmpty_LeavesLocalFreeAlone);
	RUN_TEST(test_SlabCarve_WithConstructor_CallsConstructorOncePerBlock);
	RUN_TEST(test_BlockNext_WithLinkOffset_DoesNotTouchFirstBytes);
	RUN_TEST(test_SlabRefill_EmptyAndFullyCarved_ReturnsZero);
	RUN_TEST(test_SlabPopAll_EveryBlockDistinct);
	RUN_TEST(test_RemotePush_SingleBlock_CollectRemoteReturnsItAndDecrementsUsed);
	RUN_TEST(test_RemotePush_ChainOfThree_CollectRemoteReturnsThree);
	RUN_TEST(test_RemotePush_TwoPushes_CollectRemoteReturnsBoth);
	RUN_TEST(test_RemotePush_StateNone_ReturnsZero);
	RUN_TEST(test_TryWatch_EmptyRemote_ReturnsOneAndStateIsWatch);
	RUN_TEST(test_TryWatch_PendingBlocks_ReturnsZero);
	RUN_TEST(test_RemotePush_WhileWatched_ReturnsOneAndStateNotified);
	RUN_TEST(test_ClearNotified_AfterNotified_StateNoneAndBlocksKept);
	RUN_TEST(test_RemotePushWhileWatched_StateStaysNotifiedUntilCleared);
	RUN_TEST(test_Unwatch_WhenWatched_StateNone);
	RUN_TEST(test_Unwatch_WhenNotified_LeavesNotified);
	RUN_TEST(test_CollectRemote_KeepsStateBits);
	RUN_TEST(test_Collect_RemoteAndLocal_FreeListHasAll);
}