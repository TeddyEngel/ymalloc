#include "unity/unity.h"

#include <stdint.h>

#include "heap.h"
#include "segment.h"
#include "size_class.h"
#include "slab_pool.h"
#include "ym_common.h"
#include "ym_slab.h"

/* Slab pool tests (docs/DESIGN.md section 12.5.1). The test pool leaks by
 * design: it owns a heap and slabs that are never destroyed. */

static ym_slab_pool_t pool = YM_SLAB_POOL_INITIALIZER;

#define SMALL_CLASS_SIZE 64
/* 2048-byte objects: exactly 32 per slab, so taking 32 exhausts the slab
 * and the next take must collect the returned blocks from local_free. */
#define REUSE_CLASS_SIZE 2048
#define LARGE_CLASS_SIZE 8192

static void test_SlabPoolTake_ThirtyTwoOfSixtyFourByteClass_ReturnsDistinctChainedBlocks(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(SMALL_CLASS_SIZE);

	/* Act */
	ym_block_t* first = NULL;
	ym_block_t* last = NULL;
	uint32_t count = ym_slab_pool_take(&pool, class_index, 32, &first, &last);

	/* Assert */
	TEST_ASSERT_EQUAL_UINT32(32, count);
	TEST_ASSERT_NOT_NULL(first);
	TEST_ASSERT_NOT_NULL(last);

	uint32_t seen = 0;
	ym_block_t* block = first;
	while (block != NULL)
	{
		ym_slab_t* slab = ym_slab_of(ym_segment_of(block), block);
		/* relaxed: owner was published with a release store in ym_slab_initialize */
		TEST_ASSERT_EQUAL_PTR(pool.owner, ym_atomic_load_relaxed(&slab->owner));

		for (ym_block_t* other = first; other != block; other = other->next)
			TEST_ASSERT_TRUE(other != block);

		seen++;
		block = block->next;
	}
	TEST_ASSERT_EQUAL_UINT32(32, seen);
	TEST_ASSERT_NULL(last->next);
}

static void test_SlabPoolReturn_AllBlocks_TakeAgainReusesThem(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(REUSE_CLASS_SIZE);
	ym_block_t* first = NULL;
	ym_block_t* last = NULL;
	uint32_t first_count = ym_slab_pool_take(&pool, class_index, 32, &first, &last);
	TEST_ASSERT_EQUAL_UINT32(32, first_count);

	ym_block_t* pointers[32];
	uint32_t index = 0;
	for (ym_block_t* block = first; block != NULL; block = block->next)
		pointers[index++] = block;
	TEST_ASSERT_EQUAL_UINT32(32, index);

	/* Act */
	ym_slab_pool_return(&pool, first, 32);
	ym_block_t* second_first = NULL;
	ym_block_t* second_last = NULL;
	uint32_t second_count = ym_slab_pool_take(&pool, class_index, 32, &second_first, &second_last);

	/* Assert */
	TEST_ASSERT_EQUAL_UINT32(32, second_count);
	uint32_t seen = 0;
	for (ym_block_t* block = second_first; block != NULL; block = block->next)
	{
		int found = 0;
		for (uint32_t check = 0; check < 32; check++)
		{
			if (pointers[check] == block)
			{
				found = 1;
				pointers[check] = NULL;
				break;
			}
		}
		TEST_ASSERT_TRUE(found);
		seen++;
	}
	TEST_ASSERT_EQUAL_UINT32(32, seen);
}

/* Objects per span for the large class, derived from the descriptor: the
 * 8192-byte class now spans several slabs, so the take counts below are
 * computed rather than hardcoded. */
static uint32_t large_class_objects_per_span(void)
{
	unsigned class_index = ym_size_class_of(LARGE_CLASS_SIZE);
	return ym_class_descriptors[class_index].span_slabs * YM_SLAB_SIZE / LARGE_CLASS_SIZE;
}

static void test_SlabPoolTake_MoreThanOneSlab_MovesExhaustedSlabToFull(void)
{
	/* Arrange: exhaust two spans and part of a third, so two slabs move to
	 * the full list. */
	unsigned class_index = ym_size_class_of(LARGE_CLASS_SIZE);
	uint32_t take_count = 2 * large_class_objects_per_span() + 1;

	/* Act */
	ym_block_t* first = NULL;
	ym_block_t* last = NULL;
	uint32_t count = ym_slab_pool_take(&pool, class_index, take_count, &first, &last);

	/* Assert */
	TEST_ASSERT_EQUAL_UINT32(take_count, count);
	TEST_ASSERT_EQUAL_UINT(3, ym_slab_pool_debug_slab_count(&pool, class_index));

	ym_slab_pool_return(&pool, first, count);
}

static void test_SlabPoolReturn_EverythingFromThreeSlabs_RetiresAllButOne(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(LARGE_CLASS_SIZE);
	uint32_t take_count = 2 * large_class_objects_per_span() + 1;
	ym_block_t* first = NULL;
	ym_block_t* last = NULL;
	uint32_t count = ym_slab_pool_take(&pool, class_index, take_count, &first, &last);
	TEST_ASSERT_EQUAL_UINT32(take_count, count);
	TEST_ASSERT_EQUAL_UINT(3, ym_slab_pool_debug_slab_count(&pool, class_index));

	/* Act */
	ym_slab_pool_return(&pool, first, count);

	/* Assert */
	TEST_ASSERT_EQUAL_UINT(1, ym_slab_pool_debug_slab_count(&pool, class_index));
}

void run_slab_pool_tests(void)
{
	RUN_TEST(test_SlabPoolTake_ThirtyTwoOfSixtyFourByteClass_ReturnsDistinctChainedBlocks);
	RUN_TEST(test_SlabPoolReturn_AllBlocks_TakeAgainReusesThem);
	RUN_TEST(test_SlabPoolTake_MoreThanOneSlab_MovesExhaustedSlabToFull);
	RUN_TEST(test_SlabPoolReturn_EverythingFromThreeSlabs_RetiresAllButOne);
}