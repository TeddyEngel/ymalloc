#include "unity/unity.h"

#include "ymalloc.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "heap.h"
#include "segment.h"
#include "size_class.h"
#include "slab_pool.h"
#include "ym_common.h"
#include "ym_slab.h"

/* Strategy B tests (docs/DESIGN.md sections 12.5.2 and 12.5.3). Each test
 * owns its size class: the tests share the process, and ym_class_set_strategy
 * must run before any allocation of the class. The classes of 12288, 14336,
 * 20480, 24576 and 28672 bytes are allocated by no other unit test (the
 * classes of 80, 192, 640, 3072 and 16384 bytes are). The shared pool leaks
 * by design: it owns a heap and slabs that are never destroyed. */

#define REUSE_CLASS_SIZE 12288
#define POOL_SLAB_CLASS_SIZE 14336
#define WRITABLE_CLASS_SIZE 20480
#define CROSS_THREAD_CLASS_SIZE 24576
#define THREAD_EXIT_CLASS_SIZE 28672

static int g_thread_exit_error;

static void test_ClassSetStrategy_InvalidArguments_ReturnsMinusOne(void)
{
	/* Arrange */
	unsigned valid_class_index = ym_size_class_of(32768);

	/* Act */
	int out_of_range = ym_class_set_strategy(YM_SIZE_CLASS_COUNT, YM_STRATEGY_B);
	int bad_strategy = ym_class_set_strategy(valid_class_index, 7);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(-1, out_of_range);
	TEST_ASSERT_EQUAL_INT(-1, bad_strategy);
}

static void test_StrategyB_FreedBlock_IsReusedAfterBatchRunsOut(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(REUSE_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_B));

	void* blocks[YM_POOL_BATCH];
	for (unsigned index = 0; index < YM_POOL_BATCH; index++)
	{
		blocks[index] = ym_malloc(REUSE_CLASS_SIZE);
		TEST_ASSERT_NOT_NULL(blocks[index]);
	}

	/* Act: the batch is drained, so the free list is empty; the freed block
	 * sits on local_free and the slow path moves it back to free. */
	ym_free(blocks[0]);
	void* reused = ym_malloc(REUSE_CLASS_SIZE);

	/* Assert */
	TEST_ASSERT_EQUAL_PTR(blocks[0], reused);

	for (unsigned index = 1; index < YM_POOL_BATCH; index++)
		ym_free(blocks[index]);
	ym_free(reused);
}

static void test_StrategyB_Block_LivesInSharedPoolSlab(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(POOL_SLAB_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_B));

	/* Act */
	void* pointer = ym_malloc(POOL_SLAB_CLASS_SIZE);
	TEST_ASSERT_NOT_NULL(pointer);
	ym_slab_t* slab = ym_slab_of(ym_segment_of(pointer), pointer);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(YM_STRATEGY_B, slab->strategy);
	/* relaxed: owner was published with a release store in ym_slab_initialize */
	TEST_ASSERT_EQUAL_PTR(ym_shared_pool.owner, ym_atomic_load_relaxed(&slab->owner));

	ym_free(pointer);
}

static void test_StrategyB_MediumClass_ServesWritableBlocks(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(WRITABLE_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_B));
	enum { block_count = 50 };
	void* pointers[block_count];

	/* Act */
	for (unsigned index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(WRITABLE_CLASS_SIZE);
		TEST_ASSERT_NOT_NULL(pointers[index]);
		memset(pointers[index], 0x5A, WRITABLE_CLASS_SIZE);
	}
	for (unsigned index = 0; index < block_count; index++)
		ym_free(pointers[index]);

	/* Assert: one more block comes back writable */
	void* again = ym_malloc(WRITABLE_CLASS_SIZE);
	TEST_ASSERT_NOT_NULL(again);
	memset(again, 0xA5, WRITABLE_CLASS_SIZE);
	TEST_ASSERT_EQUAL_UINT8(0xA5, ((unsigned char*)again)[WRITABLE_CLASS_SIZE - 1]);
	ym_free(again);
}

typedef struct CrossThreadFreeArguments
{
	void** pointers;
	unsigned count;
} CrossThreadFreeArguments;

static void* free_from_other_thread(void* argument)
{
	CrossThreadFreeArguments* arguments = (CrossThreadFreeArguments*)argument;
	for (unsigned index = 0; index < arguments->count; index++)
		ym_free(arguments->pointers[index]);
	return NULL;
}

static void test_StrategyB_FreeFromOtherThread_Succeeds(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(CROSS_THREAD_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_B));
	enum { block_count = 100 };
	void* pointers[block_count];
	for (unsigned index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(CROSS_THREAD_CLASS_SIZE);
		TEST_ASSERT_NOT_NULL(pointers[index]);
	}

	CrossThreadFreeArguments arguments;
	arguments.pointers = pointers;
	arguments.count = block_count;
	pthread_t thread;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, free_from_other_thread, &arguments));
	TEST_ASSERT_EQUAL_INT(0, pthread_join(thread, NULL));

	/* Act */
	void* again = ym_malloc(CROSS_THREAD_CLASS_SIZE);

	/* Assert */
	TEST_ASSERT_NOT_NULL(again);
	ym_free(again);
}

static void* allocate_and_free_then_exit(void* argument)
{
	(void)argument;
	enum { block_count = 100 };
	void* pointers[block_count];
	for (unsigned index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(THREAD_EXIT_CLASS_SIZE);
		if (pointers[index] == NULL)
		{
			g_thread_exit_error = 1;
			return NULL;
		}
	}
	for (unsigned index = 0; index < block_count; index++)
		ym_free(pointers[index]);
	return NULL;
}

static void test_StrategyB_ThreadExit_ReturnsBlocksToPool(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(THREAD_EXIT_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_B));
	g_thread_exit_error = 0;

	pthread_t thread;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, allocate_and_free_then_exit, NULL));
	TEST_ASSERT_EQUAL_INT(0, pthread_join(thread, NULL));
	TEST_ASSERT_EQUAL_INT(0, g_thread_exit_error);

	/* Act */
	unsigned slab_count = ym_slab_pool_debug_slab_count(&ym_shared_pool, class_index);

	/* Assert: the exit path returned every block; the pool retired all but
	 * its one remaining active slab. */
	TEST_ASSERT_TRUE_MESSAGE(slab_count <= 1, "pool slabs returned at thread exit");
}

void run_strategy_tests(void)
{
	RUN_TEST(test_ClassSetStrategy_InvalidArguments_ReturnsMinusOne);
	RUN_TEST(test_StrategyB_FreedBlock_IsReusedAfterBatchRunsOut);
	RUN_TEST(test_StrategyB_Block_LivesInSharedPoolSlab);
	RUN_TEST(test_StrategyB_MediumClass_ServesWritableBlocks);
	RUN_TEST(test_StrategyB_FreeFromOtherThread_Succeeds);
	RUN_TEST(test_StrategyB_ThreadExit_ReturnsBlocksToPool);
}