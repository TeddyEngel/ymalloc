#include "unity/unity.h"

#include "ymalloc.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "heap.h"
#include "segment.h"
#include "size_class.h"
#include "slab_pool.h"
#include "strategy.h"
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

/* Strategy C tests (docs/DESIGN.md section 12.5.4). The classes of 40960,
 * 49152, 81920 and 98304 bytes are allocated by no other unit test. */

#define C_BLOCK_CLASS_SIZE 40960
#define C_DEPOT_CLASS_SIZE 49152
#define C_PRODUCER_CONSUMER_CLASS_SIZE 81920
#define C_THREAD_EXIT_CLASS_SIZE 98304

static void test_StrategyC_Block_LivesInDepotPoolSlab(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(C_BLOCK_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_C));

	/* Act */
	void* pointer = ym_malloc(C_BLOCK_CLASS_SIZE);
	TEST_ASSERT_NOT_NULL(pointer);
	ym_slab_t* slab = ym_slab_of(ym_segment_of(pointer), pointer);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(YM_STRATEGY_C, slab->strategy);
	/* relaxed: owner was published with a release store in ym_slab_initialize */
	TEST_ASSERT_EQUAL_PTR(ym_depot_pool.owner, ym_atomic_load_relaxed(&slab->owner));

	ym_free(pointer);
}

typedef struct DepotMagazineArguments
{
	size_t size;
	unsigned class_index;
	uint32_t recorded_depot_count;
	int error;
} DepotMagazineArguments;

static void* allocate_and_free_three_magazines(void* argument)
{
	DepotMagazineArguments* arguments = (DepotMagazineArguments*)argument;
	enum { block_count = 3 * YM_MAGAZINE_SIZE };
	void* pointers[block_count];
	for (unsigned index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(arguments->size);
		if (pointers[index] == NULL)
		{
			arguments->error = 1;
			return NULL;
		}
	}
	for (unsigned index = 0; index < block_count; index++)
		ym_free(pointers[index]);
	arguments->recorded_depot_count = ym_strategy_debug_depot_count(arguments->class_index);
	return NULL;
}

static void test_StrategyC_FreeMoreThanTwoMagazines_PushesFullMagazineToDepot(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(C_DEPOT_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_C));

	DepotMagazineArguments arguments;
	arguments.size = C_DEPOT_CLASS_SIZE;
	arguments.class_index = class_index;
	arguments.recorded_depot_count = 0;
	arguments.error = 0;

	pthread_t thread;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, allocate_and_free_three_magazines, &arguments));
	TEST_ASSERT_EQUAL_INT(0, pthread_join(thread, NULL));
	TEST_ASSERT_EQUAL_INT(0, arguments.error);

	/* Assert: the frees shed one full magazine at every 33rd block, so three
	 * magazines' worth of frees leave two magazines on the depot; the third
	 * sits on the thread's local_free and goes back to the pool at exit. */
	TEST_ASSERT_EQUAL_UINT32(2, arguments.recorded_depot_count);
}

typedef struct ProducerConsumerArguments
{
	size_t size;
	unsigned class_index;
	void** pointers;
	uint32_t depot_before;
	uint32_t depot_after;
	int error;
} ProducerConsumerArguments;

static void* producer_thread(void* argument)
{
	ProducerConsumerArguments* arguments = (ProducerConsumerArguments*)argument;
	for (unsigned index = 0; index < 4 * YM_MAGAZINE_SIZE; index++)
	{
		void* pointer = ym_malloc(arguments->size);
		if (pointer == NULL)
		{
			arguments->error = 1;
			return NULL;
		}
		arguments->pointers[index] = pointer;
	}
	return NULL;
}

static void* consumer_thread(void* argument)
{
	ProducerConsumerArguments* arguments = (ProducerConsumerArguments*)argument;
	/* A thread that never allocates has no heap, and its frees go straight
	 * back to the pool (section 12.5.2); one allocation binds the heap so
	 * the freed blocks form magazines. */
	void* dummy = ym_malloc(arguments->size);
	if (dummy == NULL)
	{
		arguments->error = 1;
		return NULL;
	}
	ym_free(dummy);
	for (unsigned index = 0; index < 4 * YM_MAGAZINE_SIZE; index++)
		ym_free(arguments->pointers[index]);
	return NULL;
}

static void* depot_reader_thread(void* argument)
{
	ProducerConsumerArguments* arguments = (ProducerConsumerArguments*)argument;
	enum { block_count = 2 * YM_MAGAZINE_SIZE };
	void* pointers[block_count];

	arguments->depot_before = ym_strategy_debug_depot_count(arguments->class_index);
	for (unsigned index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(arguments->size);
		if (pointers[index] == NULL)
		{
			arguments->error = 1;
			return NULL;
		}
	}
	arguments->depot_after = ym_strategy_debug_depot_count(arguments->class_index);

	for (unsigned index = 0; index < block_count; index++)
		ym_free(pointers[index]);
	return NULL;
}

static void test_StrategyC_ProducerConsumer_MagazinesMoveThroughDepot(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(C_PRODUCER_CONSUMER_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_C));

	enum { producer_count = 4 * YM_MAGAZINE_SIZE };
	void* pointers[producer_count];

	ProducerConsumerArguments arguments;
	arguments.size = C_PRODUCER_CONSUMER_CLASS_SIZE;
	arguments.class_index = class_index;
	arguments.pointers = pointers;
	arguments.depot_before = 0;
	arguments.depot_after = 0;
	arguments.error = 0;

	pthread_t producer;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&producer, NULL, producer_thread, &arguments));
	TEST_ASSERT_EQUAL_INT(0, pthread_join(producer, NULL));
	TEST_ASSERT_EQUAL_INT(0, arguments.error);

	pthread_t consumer;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&consumer, NULL, consumer_thread, &arguments));
	TEST_ASSERT_EQUAL_INT(0, pthread_join(consumer, NULL));
	TEST_ASSERT_EQUAL_INT(0, arguments.error);

	/* Act */
	pthread_t reader;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&reader, NULL, depot_reader_thread, &arguments));
	TEST_ASSERT_EQUAL_INT(0, pthread_join(reader, NULL));
	TEST_ASSERT_EQUAL_INT(0, arguments.error);

	/* Assert: the consumer's frees left magazines on the depot and the
	 * reader's allocations took them, so the depot count dropped. */
	TEST_ASSERT_TRUE_MESSAGE(arguments.depot_before > 0, "depot held magazines before the reader");
	TEST_ASSERT_TRUE_MESSAGE(arguments.depot_after < arguments.depot_before, "reader took magazines from the depot");
}

static void* allocate_ten_then_exit(void* argument)
{
	(void)argument;
	enum { block_count = 10 };
	void* pointers[block_count];
	for (unsigned index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(C_THREAD_EXIT_CLASS_SIZE);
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

static void test_StrategyC_ThreadExit_ReturnsMagazinesToPool(void)
{
	/* Arrange */
	unsigned class_index = ym_size_class_of(C_THREAD_EXIT_CLASS_SIZE);
	TEST_ASSERT_EQUAL_INT(0, ym_class_set_strategy(class_index, YM_STRATEGY_C));
	g_thread_exit_error = 0;

	pthread_t thread;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, allocate_ten_then_exit, NULL));
	TEST_ASSERT_EQUAL_INT(0, pthread_join(thread, NULL));
	TEST_ASSERT_EQUAL_INT(0, g_thread_exit_error);

	/* Act: the exiting thread's blocks are back in the pool, so the class
	 * still serves a full batch of allocations and frees. */
	enum { block_count = 100 };
	void* pointers[block_count];
	for (unsigned index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(C_THREAD_EXIT_CLASS_SIZE);
		TEST_ASSERT_NOT_NULL(pointers[index]);
	}
	for (unsigned index = 0; index < block_count; index++)
		ym_free(pointers[index]);
}

void run_strategy_tests(void)
{
	RUN_TEST(test_ClassSetStrategy_InvalidArguments_ReturnsMinusOne);
	RUN_TEST(test_StrategyB_FreedBlock_IsReusedAfterBatchRunsOut);
	RUN_TEST(test_StrategyB_Block_LivesInSharedPoolSlab);
	RUN_TEST(test_StrategyB_MediumClass_ServesWritableBlocks);
	RUN_TEST(test_StrategyB_FreeFromOtherThread_Succeeds);
	RUN_TEST(test_StrategyB_ThreadExit_ReturnsBlocksToPool);
	RUN_TEST(test_StrategyC_Block_LivesInDepotPoolSlab);
	RUN_TEST(test_StrategyC_FreeMoreThanTwoMagazines_PushesFullMagazineToDepot);
	RUN_TEST(test_StrategyC_ProducerConsumer_MagazinesMoveThroughDepot);
	RUN_TEST(test_StrategyC_ThreadExit_ReturnsMagazinesToPool);
}