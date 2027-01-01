#include "unity/unity.h"

#include "ymalloc.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "heap.h"
#include "large.h"
#include "platform/os.h"
#include "platform/thread.h"
#include "segment.h"
#include "size_class.h"

/* Tests for the public entry points (src/ymalloc.c). System malloc is used
 * only for test bookkeeping arrays, never to exercise the allocator. */

void ymalloc_setUp(void)
{
	ym_heap_library_initialize();
}

static int compare_uintptr_ascending(const void* left, const void* right)
{
	uintptr_t left_value = *(const uintptr_t*)left;
	uintptr_t right_value = *(const uintptr_t*)right;
	return (left_value > right_value) - (left_value < right_value);
}

void test_Malloc_EverySmallSize_ReturnsWritableAlignedMemory(void)
{
	// Arrange
	ym_heap_library_initialize();

	// Act and Assert: every size from 1 to 1024
	for (size_t size = 1; size <= 1024; size++)
	{
		void* pointer = ym_malloc(size);
		TEST_ASSERT_NOT_NULL(pointer);
		memset(pointer, 0x5A, size);
		if (size >= 16)
			TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)pointer & 15);
		else
			TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)pointer & 7);
		ym_free(pointer);
	}

	// Act and Assert: sizes 1025 to 8192 in steps of 7
	for (size_t size = 1025; size <= 8192; size += 7)
	{
		void* pointer = ym_malloc(size);
		TEST_ASSERT_NOT_NULL(pointer);
		memset(pointer, 0x5A, size);
		if (size >= 16)
			TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)pointer & 15);
		else
			TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)pointer & 7);
		ym_free(pointer);
	}
}

void test_Malloc_Zero_ReturnsNonNull(void)
{
	// Act
	void* pointer = ym_malloc(0);

	// Assert
	TEST_ASSERT_NOT_NULL(pointer);
	ym_free(pointer);
}

void test_Malloc_MediumSizes_ReturnWritableSixteenByteAlignedMemory(void)
{
	static const size_t sizes[] = { 8193, 10000, 16384, 50000, 65536, 100000, 262144 };

	for (size_t index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++)
	{
		size_t size = sizes[index];

		// Act
		void* pointer = ym_malloc(size);

		// Assert
		TEST_ASSERT_NOT_NULL_MESSAGE(pointer, "size");
		TEST_ASSERT_EQUAL_UINT64_MESSAGE(0, (uintptr_t)pointer % 16, "alignment");
		memset(pointer, 0xA5, size);
		unsigned char* bytes = pointer;
		TEST_ASSERT_EQUAL_UINT8_MESSAGE(0xA5, bytes[0], "first byte");
		TEST_ASSERT_EQUAL_UINT8_MESSAGE(0xA5, bytes[size - 1], "last byte");
		ym_free(pointer);
	}
}

void test_Malloc_ManyMediumBlocks_AreDistinctAndDoNotOverlap(void)
{
	const size_t block_count = 40;
	const size_t block_size = 70000;

	// Arrange
	ym_heap_library_initialize();
	uintptr_t* pointers = malloc(block_count * sizeof(uintptr_t));
	TEST_ASSERT_NOT_NULL(pointers);
	uintptr_t* expected_marks = malloc(block_count * 2 * sizeof(uintptr_t));
	TEST_ASSERT_NOT_NULL(expected_marks);

	// Act: allocate, then write the index into the first and last 8 bytes
	for (size_t index = 0; index < block_count; index++)
	{
		void* pointer = ym_malloc(block_size);
		TEST_ASSERT_NOT_NULL(pointer);
		pointers[index] = (uintptr_t)pointer;
		unsigned char* bytes = pointer;
		memcpy(bytes, &index, sizeof(size_t));
		memcpy(bytes + block_size - sizeof(size_t), &index, sizeof(size_t));
		expected_marks[index * 2] = index;
		expected_marks[index * 2 + 1] = index;
	}

	// Assert: the marks survived, and sorted blocks do not overlap
	for (size_t index = 0; index < block_count; index++)
	{
		unsigned char* bytes = (unsigned char*)pointers[index];
		size_t first_mark;
		size_t last_mark;
		memcpy(&first_mark, bytes, sizeof(size_t));
		memcpy(&last_mark, bytes + block_size - sizeof(size_t), sizeof(size_t));
		TEST_ASSERT_EQUAL_UINT64(expected_marks[index * 2], first_mark);
		TEST_ASSERT_EQUAL_UINT64(expected_marks[index * 2 + 1], last_mark);
	}
	qsort(pointers, block_count, sizeof(uintptr_t), compare_uintptr_ascending);
	for (size_t index = 0; index + 1 < block_count; index++)
		TEST_ASSERT_TRUE(pointers[index] + block_size <= pointers[index + 1]);

	for (size_t index = 0; index < block_count; index++)
		ym_free((void*)pointers[index]);
	free(pointers);
	free(expected_marks);
}

void test_Free_MediumBlockThenMalloc_ReusesSpan(void)
{
	// Arrange
	void* first = ym_malloc(200000);
	TEST_ASSERT_NOT_NULL(first);

	/* The carve leaves surplus blocks on the free list; pop them all so the
	 * allocation after the free has to collect the freed block. */
	ym_slab_t* slab = ym_slab_of(ym_segment_of(first), first);
	void* drained[YM_CARVE_MINIMUM_BLOCKS];
	uint32_t drained_count = 0;
	while (slab->free != NULL)
	{
		drained[drained_count] = ym_malloc(200000);
		TEST_ASSERT_NOT_NULL(drained[drained_count]);
		drained_count++;
	}

	// Act
	ym_free(first);
	void* second = ym_malloc(200000);

	// Assert
	TEST_ASSERT_EQUAL_PTR(first, second);
	ym_free(second);
	for (uint32_t index = 0; index < drained_count; index++)
		ym_free(drained[index]);
}

void test_Malloc_AboveMediumMaximum_ReturnsLargeRegion(void)
{
	const size_t sizes[] = {
		YM_MEDIUM_SIZE_MAXIMUM + 1,
		5 * 1024 * 1024,
		64 * 1024 * 1024
	};

	for (unsigned index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++)
	{
		// Act
		void* pointer = ym_malloc(sizes[index]);

		// Assert
		TEST_ASSERT_NOT_NULL(pointer);
		TEST_ASSERT_EQUAL_INT_MESSAGE(0, (int)((uintptr_t)pointer % 16),
			"large region pointer is 16-byte aligned");
		((char*)pointer)[0] = 0x11;
		((char*)pointer)[sizes[index] - 1] = 0x22;
		ym_slab_t* slab = ym_slab_of(ym_segment_of(pointer), pointer);
		TEST_ASSERT_EQUAL_INT(YM_KIND_LARGE, slab->strategy);
		ym_free(pointer);
	}
}

void test_Free_Null_DoesNothing(void)
{
	// Act
	ym_free(NULL);

	// Assert: the allocator still works afterwards
	void* pointer = ym_malloc(16);
	TEST_ASSERT_NOT_NULL(pointer);
	ym_free(pointer);
}

void test_MallocFree_SameSize_ReusesBlock(void)
{
	// Arrange
	ym_heap_library_initialize();

	// Act
	void* first = ym_malloc(8192);
	TEST_ASSERT_NOT_NULL(first);
	void* second = ym_malloc(8192);
	TEST_ASSERT_NOT_NULL(second);
	TEST_ASSERT_TRUE(first != second);

	/* The carve leaves surplus blocks on the free list; pop them all so the
	 * allocation after the free has to collect the freed block. */
	ym_slab_t* slab = ym_slab_of(ym_segment_of(first), first);
	void* drained[YM_CARVE_MINIMUM_BLOCKS];
	uint32_t drained_count = 0;
	while (slab->free != NULL)
	{
		drained[drained_count] = ym_malloc(8192);
		TEST_ASSERT_NOT_NULL(drained[drained_count]);
		drained_count++;
	}

	ym_free(second);
	void* third = ym_malloc(8192);

	// Assert: the freed block comes back
	TEST_ASSERT_EQUAL_PTR(second, third);

	ym_free(first);
	ym_free(third);
	for (uint32_t index = 0; index < drained_count; index++)
		ym_free(drained[index]);
}

void test_Malloc_ManyObjects_AllDistinctAndNonOverlapping(void)
{
	const size_t object_count = 10000;
	const size_t object_size = 48;

	// Arrange
	ym_heap_library_initialize();
	uintptr_t* pointers = malloc(object_count * sizeof(uintptr_t));
	TEST_ASSERT_NOT_NULL(pointers);

	// Act
	for (size_t index = 0; index < object_count; index++)
	{
		void* pointer = ym_malloc(object_size);
		TEST_ASSERT_NOT_NULL(pointer);
		pointers[index] = (uintptr_t)pointer;
	}
	qsort(pointers, object_count, sizeof(uintptr_t), compare_uintptr_ascending);

	// Assert: every neighbouring pair is at least object_size apart
	for (size_t index = 1; index < object_count; index++)
		TEST_ASSERT_TRUE(pointers[index] - pointers[index - 1] >= object_size);

	for (size_t index = 0; index < object_count; index++)
		ym_free((void*)pointers[index]);
	free(pointers);
}

void test_Malloc_FillManySlabs_FreeAll_SlabsRetiredExceptOne(void)
{
	unsigned class_index = ym_size_class_of(64);
	size_t object_count = 3 * (YM_SLAB_SIZE / 64);

	// Arrange
	ym_heap_library_initialize();
	void** pointers = malloc(object_count * sizeof(void*));
	TEST_ASSERT_NOT_NULL(pointers);

	// Act: fill three slabs, then free everything in allocation order
	for (size_t index = 0; index < object_count; index++)
	{
		pointers[index] = ym_malloc(64);
		TEST_ASSERT_NOT_NULL(pointers[index]);
	}
	for (size_t index = 0; index < object_count; index++)
		ym_free(pointers[index]);

	// Assert: only the last active slab survives, nothing is left on the full list
	ym_heap_t* heap = ym_heap_thread();
	TEST_ASSERT_NULL(heap->queues[class_index].full);
	TEST_ASSERT_NOT_NULL(heap->queues[class_index].active);
	TEST_ASSERT_NULL(heap->queues[class_index].active->next);

	free(pointers);
}

void test_Malloc_SlabFull_MovesToFullListAndBackOnFree(void)
{
	unsigned class_index = ym_size_class_of(8192);

	// Arrange
	ym_heap_library_initialize();
	/* The 8192-byte class spans YM_SPAN_MINIMUM_OBJECTS blocks; the array
	 * bound covers that span plus the allocation that watches it. */
	void* pointers[YM_SPAN_MINIMUM_OBJECTS + 1];

	// Act: one allocation reveals the span size from the slab's reserved field
	pointers[0] = ym_malloc(8192);
	TEST_ASSERT_NOT_NULL(pointers[0]);
	ym_slab_t* first = ym_slab_of(ym_segment_of(pointers[0]), pointers[0]);
	uint32_t span_objects = first->reserved;
	TEST_ASSERT_TRUE_MESSAGE(span_objects <= YM_SPAN_MINIMUM_OBJECTS, "span fits the array bound");

	for (uint32_t index = 1; index < span_objects; index++)
	{
		pointers[index] = ym_malloc(8192);
		TEST_ASSERT_NOT_NULL(pointers[index]);
	}

	// Act: one more allocation finds the span full and moves it to the full list
	pointers[span_objects] = ym_malloc(8192);
	TEST_ASSERT_NOT_NULL(pointers[span_objects]);
	ym_heap_t* heap = ym_heap_thread();

	// Assert: the first span is full and on the full list
	TEST_ASSERT_EQUAL_UINT(1, first->in_full);
	TEST_ASSERT_EQUAL_PTR(first, heap->queues[class_index].full);

	// Act: a local free brings the slab back
	ym_free(pointers[0]);

	// Assert
	TEST_ASSERT_EQUAL_UINT(0, first->in_full);
	TEST_ASSERT_EQUAL_PTR(first, heap->queues[class_index].active);

	// Act: free the rest so the heap stays clean for later tests
	for (uint32_t index = 1; index <= span_objects; index++)
		ym_free(pointers[index]);
}

/* Result passed out of the worker threads; Unity asserts must run on the
 * main thread, so the workers record facts and the test asserts them. */
typedef struct ym_remote_free_result_s
{
	/* The 8192-byte class spans YM_SPAN_MINIMUM_OBJECTS blocks; the actual
	 * count is derived from the slab's reserved field at runtime. */
	void* pointers[YM_SPAN_MINIMUM_OBJECTS];
	uint32_t span_objects;
	int same_slab;
	int sets_equal;
} ym_remote_free_result_t;

typedef struct ym_notify_result_s
{
	/* Two spans' worth: the test fills two spans so the second is full and
	 * active, forcing the next allocation through the slow path. */
	void* pointers[2 * YM_SPAN_MINIMUM_OBJECTS];
	void* target;
	void* reused;
} ym_notify_result_t;

typedef struct ym_heap_reuse_result_s
{
	ym_heap_t* heap;
} ym_heap_reuse_result_t;

static void* free_span_pointers_thread(void* argument)
{
	ym_remote_free_result_t* result = argument;
	for (uint32_t index = 0; index < result->span_objects; index++)
		ym_free(result->pointers[index]);
	return NULL;
}

/* Runs the whole remote-free exchange in a worker thread so it starts from
 * a fresh heap; the worker frees everything before exiting so the heap
 * returns to the pool empty. */
static void* remote_free_owner_thread(void* argument)
{
	ym_remote_free_result_t* result = argument;

	// One allocation reveals the span size from the slab's reserved field
	result->pointers[0] = ym_malloc(8192);
	if (result->pointers[0] == NULL)
		return NULL;
	ym_slab_t* slab = ym_slab_of(ym_segment_of(result->pointers[0]), result->pointers[0]);
	uint32_t span_objects = slab->reserved;
	if (span_objects > YM_SPAN_MINIMUM_OBJECTS)
		return NULL;
	result->span_objects = span_objects;

	// Fill the span with 8192-byte objects
	for (uint32_t index = 1; index < span_objects; index++)
	{
		result->pointers[index] = ym_malloc(8192);
		if (result->pointers[index] == NULL)
			return NULL;
	}

	// Record whether all blocks share one span
	result->same_slab = 1;
	for (uint32_t index = 1; index < span_objects; index++)
	{
		ym_slab_t* other = ym_slab_of(ym_segment_of(result->pointers[index]), result->pointers[index]);
		if (other != slab)
		{
			result->same_slab = 0;
			break;
		}
	}

	// Another thread frees every block of the span
	pthread_t free_thread;
	pthread_create(&free_thread, NULL, free_span_pointers_thread, result);
	pthread_join(free_thread, NULL);

	// Allocate again and compare the two sets of pointers
	void* second[YM_SPAN_MINIMUM_OBJECTS];
	for (uint32_t index = 0; index < span_objects; index++)
		second[index] = ym_malloc(8192);

	uintptr_t first_sorted[YM_SPAN_MINIMUM_OBJECTS];
	uintptr_t second_sorted[YM_SPAN_MINIMUM_OBJECTS];
	for (uint32_t index = 0; index < span_objects; index++)
	{
		first_sorted[index] = (uintptr_t)result->pointers[index];
		second_sorted[index] = (uintptr_t)second[index];
	}
	qsort(first_sorted, span_objects, sizeof(uintptr_t), compare_uintptr_ascending);
	qsort(second_sorted, span_objects, sizeof(uintptr_t), compare_uintptr_ascending);
	result->sets_equal = 1;
	for (uint32_t index = 0; index < span_objects; index++)
	{
		if (first_sorted[index] != second_sorted[index])
		{
			result->sets_equal = 0;
			break;
		}
	}

	// Free everything so the heap returns to the pool empty
	for (uint32_t index = 0; index < span_objects; index++)
		ym_free(second[index]);
	return NULL;
}

void test_Free_FromOtherThread_IsCollectedByOwner(void)
{
	// Arrange
	ym_remote_free_result_t result;
	memset(&result, 0, sizeof(result));

	// Act
	pthread_t worker;
	pthread_create(&worker, NULL, remote_free_owner_thread, &result);
	pthread_join(worker, NULL);

	// Assert
	TEST_ASSERT_TRUE(result.same_slab);
	TEST_ASSERT_TRUE(result.sets_equal);
}

static void* free_single_pointer_thread(void* argument)
{
	ym_free(*(void**)argument);
	return NULL;
}

/* Same worker-thread pattern as the test above: fresh heap, everything
 * freed before the worker exits. */
static void* remote_full_slab_owner_thread(void* argument)
{
	ym_notify_result_t* result = argument;

	/* One allocation reveals the span size from the slab's reserved field.
	 * Fill two spans: starting the second span watches the first and moves
	 * it to the full list, and the second ends up full and active, so the
	 * next allocation runs the slow path, drains the notification and
	 * collects the remotely freed block from the first span. */
	result->pointers[0] = ym_malloc(8192);
	if (result->pointers[0] == NULL)
		return NULL;
	ym_slab_t* slab = ym_slab_of(ym_segment_of(result->pointers[0]), result->pointers[0]);
	uint32_t span_objects = slab->reserved;
	if (span_objects > YM_SPAN_MINIMUM_OBJECTS)
		return NULL;

	uint32_t total_objects = 2 * span_objects;
	for (uint32_t index = 1; index < total_objects; index++)
	{
		result->pointers[index] = ym_malloc(8192);
		if (result->pointers[index] == NULL)
			return NULL;
	}
	result->target = result->pointers[0];

	// Another thread frees the target, which sits in a watched full slab
	pthread_t free_thread;
	pthread_create(&free_thread, NULL, free_single_pointer_thread, &result->target);
	pthread_join(free_thread, NULL);

	// The next allocation must reuse the remotely freed block
	result->reused = ym_malloc(8192);

	// Free everything so the heap returns to the pool empty
	for (uint32_t index = 1; index < total_objects; index++)
		ym_free(result->pointers[index]);
	ym_free(result->reused);
	return NULL;
}

void test_Free_FromOtherThreadIntoFullSlab_NotifiesOwner(void)
{
	// Arrange
	ym_notify_result_t result;
	memset(&result, 0, sizeof(result));

	// Act
	pthread_t worker;
	pthread_create(&worker, NULL, remote_full_slab_owner_thread, &result);
	pthread_join(worker, NULL);

	// Assert
	TEST_ASSERT_NOT_NULL(result.reused);
	TEST_ASSERT_EQUAL_PTR(result.target, result.reused);
}

static void* allocate_free_thread(void* argument)
{
	ym_heap_reuse_result_t* result = argument;
	void* pointer = ym_malloc(64);
	if (pointer != NULL)
		ym_free(pointer);
	result->heap = ym_heap_thread();
	return NULL;
}

void test_ThreadExit_HeapReturnsToPoolAndIsReused(void)
{
	// Arrange
	ym_heap_reuse_result_t first_result;
	ym_heap_reuse_result_t second_result;
	memset(&first_result, 0, sizeof(first_result));
	memset(&second_result, 0, sizeof(second_result));

	// Act: thread A allocates, frees and exits; thread B does the same
	pthread_t first_thread;
	pthread_create(&first_thread, NULL, allocate_free_thread, &first_result);
	pthread_join(first_thread, NULL);

	pthread_t second_thread;
	pthread_create(&second_thread, NULL, allocate_free_thread, &second_result);
	pthread_join(second_thread, NULL);

	// Assert: B adopted A's heap from the pool
	TEST_ASSERT_TRUE(first_result.heap != &ym_empty_heap);
	TEST_ASSERT_EQUAL_PTR(first_result.heap, second_result.heap);
}

/* Handshake for the remote-batching tests: the owner and the freer exchange
 * phases over a mutex and two condition variables; facts are recorded in the
 * context and asserted on the main thread after both threads finished. */
typedef struct ym_batch_handshake_s
{
	pthread_mutex_t mutex;
	pthread_cond_t owner_condition;
	pthread_cond_t freer_condition;
	int phase;
} ym_batch_handshake_t;

static void batch_handshake_initialize(ym_batch_handshake_t* handshake)
{
	pthread_mutex_init(&handshake->mutex, NULL);
	pthread_cond_init(&handshake->owner_condition, NULL);
	pthread_cond_init(&handshake->freer_condition, NULL);
	handshake->phase = 0;
}

#define BATCH_BELOW_LIMIT_FREED_COUNT 8 /* below the 32-entry batch limit */

typedef struct ym_batch_below_limit_result_s
{
	/* The 8192-byte class spans YM_SPAN_MINIMUM_OBJECTS blocks; the actual
	 * count is derived from the slab's reserved field at runtime. */
	ym_batch_handshake_t handshake;
	void* pointers[YM_SPAN_MINIMUM_OBJECTS];
	ym_slab_t* slab;
	uintptr_t bits_before_flush;
	uintptr_t bits_after_flush;
	int sets_equal;
} ym_batch_below_limit_result_t;

static void* batch_below_limit_freer_thread(void* argument)
{
	ym_batch_below_limit_result_t* result = argument;

	/* Give the freer thread a heap of its own before freeing remotely. */
	void* own = ym_malloc(16);
	ym_free(own);

	pthread_mutex_lock(&result->handshake.mutex);
	while (result->handshake.phase < 1)
		pthread_cond_wait(&result->handshake.freer_condition, &result->handshake.mutex);
	for (int index = 0; index < BATCH_BELOW_LIMIT_FREED_COUNT; index++)
		ym_free(result->pointers[index]);
	result->handshake.phase = 2;
	pthread_cond_broadcast(&result->handshake.owner_condition);
	while (result->handshake.phase < 3)
		pthread_cond_wait(&result->handshake.freer_condition, &result->handshake.mutex);
	ym_thread_flush();
	result->handshake.phase = 4;
	pthread_cond_broadcast(&result->handshake.owner_condition);
	pthread_mutex_unlock(&result->handshake.mutex);
	return NULL;
}

static void* batch_below_limit_owner_thread(void* argument)
{
	ym_batch_below_limit_result_t* result = argument;

	/* One allocation reveals the span size from the slab's reserved field;
	 * fill the span so the next allocation has to collect. */
	result->pointers[0] = ym_malloc(8192);
	if (result->pointers[0] == NULL)
		return NULL;
	result->slab = ym_slab_of(ym_segment_of(result->pointers[0]), result->pointers[0]);
	uint32_t span_objects = result->slab->reserved;
	if (span_objects > YM_SPAN_MINIMUM_OBJECTS)
		return NULL;
	for (uint32_t index = 1; index < span_objects; index++)
	{
		result->pointers[index] = ym_malloc(8192);
		if (result->pointers[index] == NULL)
			return NULL;
	}

	pthread_t freer;
	pthread_create(&freer, NULL, batch_below_limit_freer_thread, result);

	pthread_mutex_lock(&result->handshake.mutex);
	result->handshake.phase = 1;
	pthread_cond_broadcast(&result->handshake.freer_condition);
	while (result->handshake.phase < 2)
		pthread_cond_wait(&result->handshake.owner_condition, &result->handshake.mutex);
	result->bits_before_flush = ym_atomic_load_acquire(&result->slab->remote_free) & ~YM_NOTIFY_MASK;
	result->handshake.phase = 3;
	pthread_cond_broadcast(&result->handshake.freer_condition);
	while (result->handshake.phase < 4)
		pthread_cond_wait(&result->handshake.owner_condition, &result->handshake.mutex);
	result->bits_after_flush = ym_atomic_load_acquire(&result->slab->remote_free) & ~YM_NOTIFY_MASK;
	pthread_mutex_unlock(&result->handshake.mutex);
	pthread_join(freer, NULL);

	/* The span is full, so these allocations collect the flushed blocks. */
	void* second[BATCH_BELOW_LIMIT_FREED_COUNT];
	for (int index = 0; index < BATCH_BELOW_LIMIT_FREED_COUNT; index++)
		second[index] = ym_malloc(8192);

	uintptr_t first_sorted[BATCH_BELOW_LIMIT_FREED_COUNT];
	uintptr_t second_sorted[BATCH_BELOW_LIMIT_FREED_COUNT];
	for (int index = 0; index < BATCH_BELOW_LIMIT_FREED_COUNT; index++)
	{
		first_sorted[index] = (uintptr_t)result->pointers[index];
		second_sorted[index] = (uintptr_t)second[index];
	}
	qsort(first_sorted, BATCH_BELOW_LIMIT_FREED_COUNT, sizeof(uintptr_t), compare_uintptr_ascending);
	qsort(second_sorted, BATCH_BELOW_LIMIT_FREED_COUNT, sizeof(uintptr_t), compare_uintptr_ascending);
	result->sets_equal = 1;
	for (int index = 0; index < BATCH_BELOW_LIMIT_FREED_COUNT; index++)
	{
		if (first_sorted[index] != second_sorted[index])
		{
			result->sets_equal = 0;
			break;
		}
	}

	for (int index = 0; index < BATCH_BELOW_LIMIT_FREED_COUNT; index++)
		ym_free(second[index]);
	return NULL;
}

void test_RemoteFree_BatchBelowLimit_StaysInFreeingThreadUntilFlush(void)
{
	// Arrange
	ym_batch_below_limit_result_t result;
	memset(&result, 0, sizeof(result));
	batch_handshake_initialize(&result.handshake);

	// Act
	pthread_t owner;
	pthread_create(&owner, NULL, batch_below_limit_owner_thread, &result);
	pthread_join(owner, NULL);

	// Assert: below the batch limit the blocks stayed in the freer's cache
	TEST_ASSERT_EQUAL_UINT64(0, result.bits_before_flush);
	TEST_ASSERT_TRUE(result.bits_after_flush != 0);
	TEST_ASSERT_TRUE(result.sets_equal);
}

typedef struct ym_batch_limit_result_s
{
	ym_batch_handshake_t handshake;
	void* pointers[64];
	ym_slab_t* slab;
	uintptr_t bits_after_limit;
} ym_batch_limit_result_t;

static void* batch_limit_freer_thread(void* argument)
{
	ym_batch_limit_result_t* result = argument;

	void* own = ym_malloc(16);
	ym_free(own);

	pthread_mutex_lock(&result->handshake.mutex);
	while (result->handshake.phase < 1)
		pthread_cond_wait(&result->handshake.freer_condition, &result->handshake.mutex);
	for (int index = 0; index < 32; index++)
		ym_free(result->pointers[index]);
	result->handshake.phase = 2;
	pthread_cond_broadcast(&result->handshake.owner_condition);
	while (result->handshake.phase < 3)
		pthread_cond_wait(&result->handshake.freer_condition, &result->handshake.mutex);
	pthread_mutex_unlock(&result->handshake.mutex);
	return NULL;
}

static void* batch_limit_owner_thread(void* argument)
{
	ym_batch_limit_result_t* result = argument;

	for (int index = 0; index < 64; index++)
	{
		result->pointers[index] = ym_malloc(1024);
		if (result->pointers[index] == NULL)
			return NULL;
	}
	result->slab = ym_slab_of(ym_segment_of(result->pointers[0]), result->pointers[0]);

	pthread_t freer;
	pthread_create(&freer, NULL, batch_limit_freer_thread, result);

	pthread_mutex_lock(&result->handshake.mutex);
	result->handshake.phase = 1;
	pthread_cond_broadcast(&result->handshake.freer_condition);
	while (result->handshake.phase < 2)
		pthread_cond_wait(&result->handshake.owner_condition, &result->handshake.mutex);
	result->bits_after_limit = ym_atomic_load_acquire(&result->slab->remote_free) & ~YM_NOTIFY_MASK;
	result->handshake.phase = 3;
	pthread_cond_broadcast(&result->handshake.freer_condition);
	pthread_mutex_unlock(&result->handshake.mutex);
	pthread_join(freer, NULL);

	/* Reclaim the remotely freed blocks, then free everything locally. */
	for (int index = 0; index < 32; index++)
		ym_free(ym_malloc(1024));
	for (int index = 32; index < 64; index++)
		ym_free(result->pointers[index]);
	return NULL;
}

void test_RemoteFree_ReachingBatchLimit_FlushesAutomatically(void)
{
	// Arrange
	ym_batch_limit_result_t result;
	memset(&result, 0, sizeof(result));
	batch_handshake_initialize(&result.handshake);

	// Act
	pthread_t owner;
	pthread_create(&owner, NULL, batch_limit_owner_thread, &result);
	pthread_join(owner, NULL);

	// Assert: the 32nd free hit the batch limit and flushed without a flush call
	TEST_ASSERT_TRUE(result.bits_after_limit != 0);
}

/* One more distinct slab than the remote cache has entries, so the last
 * free forces an eviction flush. */
#define EVICTION_SAMPLE_COUNT 17

typedef struct ym_batch_eviction_result_s
{
	ym_batch_handshake_t handshake;
	/* The 8192-byte class spans YM_SPAN_MINIMUM_OBJECTS blocks; the stride
	 * between span heads is derived from the slab's reserved field, so the
	 * array holds one block per span plus the first block of the last. */
	void* pointers[(EVICTION_SAMPLE_COUNT - 1) * YM_SPAN_MINIMUM_OBJECTS + 1];
	void* samples[EVICTION_SAMPLE_COUNT];
	ym_slab_t* slabs[EVICTION_SAMPLE_COUNT];
	int slabs_distinct;
	int at_least_one_set;
} ym_batch_eviction_result_t;

static void* batch_eviction_freer_thread(void* argument)
{
	ym_batch_eviction_result_t* result = argument;

	void* own = ym_malloc(16);
	ym_free(own);

	pthread_mutex_lock(&result->handshake.mutex);
	while (result->handshake.phase < 1)
		pthread_cond_wait(&result->handshake.freer_condition, &result->handshake.mutex);
	for (int index = 0; index < EVICTION_SAMPLE_COUNT; index++)
		ym_free(result->samples[index]);
	result->handshake.phase = 2;
	pthread_cond_broadcast(&result->handshake.owner_condition);
	while (result->handshake.phase < 3)
		pthread_cond_wait(&result->handshake.freer_condition, &result->handshake.mutex);
	pthread_mutex_unlock(&result->handshake.mutex);
	return NULL;
}

static void* batch_eviction_owner_thread(void* argument)
{
	ym_batch_eviction_result_t* result = argument;

	/* One allocation reveals the span size from the slab's reserved field;
	 * the stride between span heads is the span size. */
	result->pointers[0] = ym_malloc(8192);
	if (result->pointers[0] == NULL)
		return NULL;
	uint32_t stride = ym_slab_of(ym_segment_of(result->pointers[0]), result->pointers[0])->reserved;
	if (stride > YM_SPAN_MINIMUM_OBJECTS)
		return NULL;

	uint32_t allocation_count = (EVICTION_SAMPLE_COUNT - 1) * stride + 1;
	for (uint32_t index = 1; index < allocation_count; index++)
	{
		result->pointers[index] = ym_malloc(8192);
		if (result->pointers[index] == NULL)
			return NULL;
	}

	result->slabs_distinct = 1;
	for (int index = 0; index < EVICTION_SAMPLE_COUNT; index++)
	{
		result->samples[index] = result->pointers[(uint32_t)index * stride];
		result->slabs[index] = ym_slab_of(ym_segment_of(result->samples[index]), result->samples[index]);
		for (int other = 0; other < index; other++)
		{
			if (result->slabs[other] == result->slabs[index])
			{
				result->slabs_distinct = 0;
				break;
			}
		}
	}

	pthread_t freer;
	pthread_create(&freer, NULL, batch_eviction_freer_thread, result);

	pthread_mutex_lock(&result->handshake.mutex);
	result->handshake.phase = 1;
	pthread_cond_broadcast(&result->handshake.freer_condition);
	while (result->handshake.phase < 2)
		pthread_cond_wait(&result->handshake.owner_condition, &result->handshake.mutex);
	result->at_least_one_set = 0;
	for (int index = 0; index < EVICTION_SAMPLE_COUNT; index++)
	{
		uintptr_t bits = ym_atomic_load_acquire(&result->slabs[index]->remote_free) & ~YM_NOTIFY_MASK;
		if (bits != 0)
			result->at_least_one_set = 1;
	}
	result->handshake.phase = 3;
	pthread_cond_broadcast(&result->handshake.freer_condition);
	pthread_mutex_unlock(&result->handshake.mutex);
	pthread_join(freer, NULL);

	/* Reclaim the remotely freed samples, then free everything locally. */
	for (int index = 0; index < EVICTION_SAMPLE_COUNT; index++)
		ym_free(ym_malloc(8192));
	for (uint32_t index = 0; index < allocation_count; index++)
	{
		int is_sample = 0;
		for (int sample = 0; sample < EVICTION_SAMPLE_COUNT; sample++)
		{
			if (result->pointers[index] == result->samples[sample])
			{
				is_sample = 1;
				break;
			}
		}
		if (!is_sample)
			ym_free(result->pointers[index]);
	}
	return NULL;
}

void test_RemoteFree_TwoSlabsSameEntry_EvictionFlushesFirst(void)
{
	// Arrange
	ym_batch_eviction_result_t result;
	memset(&result, 0, sizeof(result));
	batch_handshake_initialize(&result.handshake);

	// Act
	pthread_t owner;
	pthread_create(&owner, NULL, batch_eviction_owner_thread, &result);
	pthread_join(owner, NULL);

	// Assert: 17 slabs over 16 entries force at least one eviction flush
	TEST_ASSERT_TRUE(result.slabs_distinct);
	TEST_ASSERT_TRUE(result.at_least_one_set);
}

typedef struct ym_batch_exit_result_s
{
	ym_batch_handshake_t handshake;
	void* pointers[8];
	ym_slab_t* slab;
	uintptr_t bits_after_exit;
} ym_batch_exit_result_t;

static void* batch_exit_freer_thread(void* argument)
{
	ym_batch_exit_result_t* result = argument;

	void* own = ym_malloc(16);
	ym_free(own);

	pthread_mutex_lock(&result->handshake.mutex);
	while (result->handshake.phase < 1)
		pthread_cond_wait(&result->handshake.freer_condition, &result->handshake.mutex);
	for (int index = 0; index < 3; index++)
		ym_free(result->pointers[index]);
	result->handshake.phase = 2;
	pthread_cond_broadcast(&result->handshake.owner_condition);
	pthread_mutex_unlock(&result->handshake.mutex);
	return NULL;
}

static void* batch_exit_owner_thread(void* argument)
{
	ym_batch_exit_result_t* result = argument;

	for (int index = 0; index < 8; index++)
	{
		result->pointers[index] = ym_malloc(8192);
		if (result->pointers[index] == NULL)
			return NULL;
	}
	result->slab = ym_slab_of(ym_segment_of(result->pointers[0]), result->pointers[0]);

	pthread_t freer;
	pthread_create(&freer, NULL, batch_exit_freer_thread, result);

	pthread_mutex_lock(&result->handshake.mutex);
	result->handshake.phase = 1;
	pthread_cond_broadcast(&result->handshake.freer_condition);
	while (result->handshake.phase < 2)
		pthread_cond_wait(&result->handshake.owner_condition, &result->handshake.mutex);
	pthread_mutex_unlock(&result->handshake.mutex);
	pthread_join(freer, NULL);

	result->bits_after_exit = ym_atomic_load_acquire(&result->slab->remote_free) & ~YM_NOTIFY_MASK;

	/* Reclaim the remotely freed blocks, then free everything locally. */
	for (int index = 0; index < 3; index++)
		ym_free(ym_malloc(8192));
	for (int index = 3; index < 8; index++)
		ym_free(result->pointers[index]);
	return NULL;
}

void test_RemoteFree_ThreadExitWithPendingBatch_FlushesOnExit(void)
{
	// Arrange
	ym_batch_exit_result_t result;
	memset(&result, 0, sizeof(result));
	batch_handshake_initialize(&result.handshake);

	// Act
	pthread_t owner;
	pthread_create(&owner, NULL, batch_exit_owner_thread, &result);
	pthread_join(owner, NULL);

	// Assert: the freer's thread-exit destructor flushed the pending batch
	TEST_ASSERT_TRUE(result.bits_after_exit != 0);
}

void test_UsableSize_Null_ReturnsZero(void)
{
	// Act
	size_t usable = ym_usable_size(NULL);

	// Assert
	TEST_ASSERT_EQUAL_UINT64(0, (uint64_t)usable);
}

void test_UsableSize_SmallAndMediumSizes_ReturnsClassSize(void)
{
	static const size_t sizes[] = { 1, 8, 9, 100, 1024, 1025, 8192, 8193, 100000, 262144 };

	for (unsigned index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++)
	{
		// Act
		void* pointer = ym_malloc(sizes[index]);
		TEST_ASSERT_NOT_NULL(pointer);
		size_t usable = ym_usable_size(pointer);
		size_t class_size = ym_size_class_size(ym_size_class_of(sizes[index]));

		// Assert: the usable size is exactly the class size and covers the request
		TEST_ASSERT_EQUAL_UINT64_MESSAGE((uint64_t)class_size, (uint64_t)usable,
			"usable size equals the class size");
		TEST_ASSERT_TRUE_MESSAGE(usable >= sizes[index], "usable size covers the request");
		ym_free(pointer);
	}
}

void test_UsableSize_LargeSize_IsAtLeastRequestedAndPageRounded(void)
{
	const size_t size = 1000001;

	// Act
	void* pointer = ym_malloc(size);
	TEST_ASSERT_NOT_NULL(pointer);
	size_t usable = ym_usable_size(pointer);
	size_t page_size = ym_os_page_size();

	// Assert: at least the request, and the payload ends on a page boundary
	TEST_ASSERT_TRUE(usable >= size);
	TEST_ASSERT_EQUAL_UINT64(0, (uint64_t)((usable + page_size) % page_size));
	ym_free(pointer);
}

void test_Calloc_SmallBlockReused_IsZeroed(void)
{
	// Arrange: a dirty 100-byte block goes back to the slab
	void* pointer = ym_malloc(100);
	TEST_ASSERT_NOT_NULL(pointer);
	memset(pointer, 0xFF, 100);
	ym_free(pointer);

	// Act: the same class serves the calloc
	void* zeroed = ym_calloc(10, 10);

	// Assert
	TEST_ASSERT_NOT_NULL(zeroed);
	unsigned char* bytes = zeroed;
	int nonzero_count = 0;
	for (size_t index = 0; index < 100; index++)
		if (bytes[index] != 0)
			nonzero_count++;
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, nonzero_count, "nonzero bytes");
	ym_free(zeroed);
}

void test_Calloc_MediumBlockReused_IsZeroed(void)
{
	// Arrange: a dirty 50000-byte block goes back to the slab
	void* pointer = ym_malloc(50000);
	TEST_ASSERT_NOT_NULL(pointer);
	memset(pointer, 0xFF, 50000);
	ym_free(pointer);

	// Act
	void* zeroed = ym_calloc(5, 10000);

	// Assert
	TEST_ASSERT_NOT_NULL(zeroed);
	unsigned char* bytes = zeroed;
	int nonzero_count = 0;
	for (size_t index = 0; index < 50000; index++)
		if (bytes[index] != 0)
			nonzero_count++;
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, nonzero_count, "nonzero bytes");
	ym_free(zeroed);
}

void test_Calloc_LargeRegionFromCache_IsZeroed(void)
{
	const size_t size = 2 * 1024 * 1024;

	// Arrange: start from an empty cache, dirty a 2 MiB region, free it
	ym_large_cache_flush();
	void* pointer = ym_malloc(size);
	TEST_ASSERT_NOT_NULL(pointer);
	memset(pointer, 0xFF, size);
	ym_free(pointer);

	// Act: the calloc must reuse the cached region
	void* zeroed = ym_calloc(1, size);

	// Assert
	TEST_ASSERT_EQUAL_PTR_MESSAGE(pointer, zeroed, "region reused from the large cache");
	unsigned char* bytes = zeroed;
	int nonzero_count = 0;
	for (size_t index = 0; index < size; index++)
		if (bytes[index] != 0)
			nonzero_count++;
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, nonzero_count, "nonzero bytes");
	ym_free(zeroed);
}

void test_Calloc_Overflow_ReturnsNullAndSetsEnomem(void)
{
	// Arrange
	errno = 0;

	// Act
	void* pointer = ym_calloc(SIZE_MAX / 2 + 1, 4);

	// Assert
	TEST_ASSERT_NULL(pointer);
	TEST_ASSERT_EQUAL_INT_MESSAGE(ENOMEM, errno, "errno");
}

void test_Calloc_ZeroCount_ReturnsFreeablePointer(void)
{
	// Act
	void* pointer = ym_calloc(0, 16);

	// Assert
	TEST_ASSERT_NOT_NULL(pointer);
	ym_free(pointer);
}

void test_Malloc_ImpossibleSize_ReturnsNullAndSetsEnomem(void)
{
	// Arrange
	errno = 0;

	// Act
	void* pointer = ym_malloc(SIZE_MAX);

	// Assert
	TEST_ASSERT_NULL(pointer);
	TEST_ASSERT_EQUAL_INT_MESSAGE(ENOMEM, errno, "errno");
}

typedef struct
{
	void* pointer;
} ym_realloc_thread_result_t;

static void* allocate_two_hundred_bytes_thread(void* argument)
{
	ym_realloc_thread_result_t* result = argument;
	result->pointer = ym_malloc(200);
	return NULL;
}

void test_Realloc_NullPointer_BehavesLikeMalloc(void)
{
	// Act
	void* pointer = ym_realloc(NULL, 100);

	// Assert
	TEST_ASSERT_NOT_NULL(pointer);
	memset(pointer, 0xAB, 100);
	ym_free(pointer);
}

void test_Realloc_ZeroSize_FreesAndReturnsMinimumBlock(void)
{
	// Arrange
	void* pointer = ym_malloc(100);
	TEST_ASSERT_NOT_NULL(pointer);

	// Act
	void* resized = ym_realloc(pointer, 0);

	// Assert
	TEST_ASSERT_NOT_NULL(resized);
	ym_free(resized);
}

void test_Realloc_ShrinkWithinHalfOfUsable_ReturnsSamePointer(void)
{
	// Arrange
	void* pointer = ym_malloc(1000);
	TEST_ASSERT_NOT_NULL(pointer);
	TEST_ASSERT_EQUAL_UINT32_MESSAGE(1024, (uint32_t)ym_usable_size(pointer), "usable size");

	// Act
	void* resized = ym_realloc(pointer, 600);

	// Assert
	TEST_ASSERT_EQUAL_PTR_MESSAGE(pointer, resized, "same pointer kept");
	ym_free(resized);
}

void test_Realloc_ShrinkBelowHalf_MovesAndKeepsPrefix(void)
{
	// Arrange
	void* pointer = ym_malloc(1000);
	TEST_ASSERT_NOT_NULL(pointer);
	for (size_t index = 0; index < 1000; index++)
		((unsigned char*)pointer)[index] = (unsigned char)(index & 0xFF);

	// Act
	void* resized = ym_realloc(pointer, 100);

	// Assert
	TEST_ASSERT_NOT_NULL(resized);
	TEST_ASSERT_NOT_EQUAL_MESSAGE(pointer, resized, "block moved");
	for (size_t index = 0; index < 100; index++)
		TEST_ASSERT_EQUAL_INT_MESSAGE((int)(index & 0xFF), ((unsigned char*)resized)[index], "prefix intact");
	ym_free(resized);
}

void test_Realloc_GrowAcrossSmallMediumAndLarge_PreservesContents(void)
{
	// Arrange
	const size_t sizes[] = {50, 5000, 70000, 300000, 3 * 1024 * 1024};
	const size_t size_count = sizeof(sizes) / sizeof(sizes[0]);
	void* pointer = ym_malloc(sizes[0]);
	TEST_ASSERT_NOT_NULL(pointer);
	for (size_t index = 0; index < sizes[0]; index++)
		((unsigned char*)pointer)[index] = (unsigned char)(index & 0xFF);

	for (size_t step = 1; step < size_count; step++)
	{
		// Act
		pointer = ym_realloc(pointer, sizes[step]);
		TEST_ASSERT_NOT_NULL(pointer);

		// Assert: everything written before the grow survives it
		for (size_t index = 0; index < sizes[step - 1]; index++)
			TEST_ASSERT_EQUAL_INT_MESSAGE((int)(index & 0xFF), ((unsigned char*)pointer)[index],
				"previous contents preserved");

		// Write a pattern over the whole block; the next grow must keep it
		for (size_t index = 0; index < sizes[step]; index++)
			((unsigned char*)pointer)[index] = (unsigned char)(index & 0xFF);
	}
	ym_free(pointer);
}

void test_Realloc_ImpossibleSize_ReturnsNullAndKeepsOriginal(void)
{
	// Arrange
	void* pointer = ym_malloc(64);
	TEST_ASSERT_NOT_NULL(pointer);
	for (size_t index = 0; index < 64; index++)
		((unsigned char*)pointer)[index] = (unsigned char)(index ^ 0x5A);
	errno = 0;

	// Act
	void* resized = ym_realloc(pointer, SIZE_MAX - 10);

	// Assert
	TEST_ASSERT_NULL(resized);
	TEST_ASSERT_EQUAL_INT_MESSAGE(ENOMEM, errno, "errno");
	for (size_t index = 0; index < 64; index++)
		TEST_ASSERT_EQUAL_INT_MESSAGE((int)(index ^ 0x5A), ((unsigned char*)pointer)[index],
			"original block untouched");
	ym_free(pointer);
}

void test_Realloc_PointerFromOtherThread_Works(void)
{
	// Arrange
	ym_realloc_thread_result_t result;
	memset(&result, 0, sizeof(result));
	pthread_t worker;
	pthread_create(&worker, NULL, allocate_two_hundred_bytes_thread, &result);
	pthread_join(worker, NULL);
	TEST_ASSERT_NOT_NULL(result.pointer);
	for (size_t index = 0; index < 200; index++)
		((unsigned char*)result.pointer)[index] = (unsigned char)(index & 0xFF);

	// Act
	void* resized = ym_realloc(result.pointer, 20000);

	// Assert
	TEST_ASSERT_NOT_NULL(resized);
	for (size_t index = 0; index < 200; index++)
		TEST_ASSERT_EQUAL_INT_MESSAGE((int)(index & 0xFF), ((unsigned char*)resized)[index],
			"content preserved");
	ym_free(resized);
}

void test_Realloc_GrowPastSmallClasses_MovesToHeadroomRegion(void)
{
	// Arrange
	void* pointer = ym_malloc(4000);
	TEST_ASSERT_NOT_NULL(pointer);
	for (size_t index = 0; index < 4000; index++)
		((unsigned char*)pointer)[index] = (unsigned char)(index & 0xFF);

	// Act
	void* resized = ym_realloc(pointer, 10000);

	// Assert
	TEST_ASSERT_NOT_NULL(resized);
	TEST_ASSERT_EQUAL_INT_MESSAGE(YM_KIND_LARGE,
		ym_slab_of(ym_segment_of(resized), resized)->strategy, "large strategy");
	TEST_ASSERT_TRUE_MESSAGE(ym_usable_size(resized) >= YM_SEGMENT_SIZE - ym_os_page_size(),
		"virtual headroom reserved");
	for (size_t index = 0; index < 4000; index++)
		TEST_ASSERT_EQUAL_INT_MESSAGE((int)(index & 0xFF), ((unsigned char*)resized)[index],
			"previous contents preserved");
	ym_free(resized);
}

void test_Realloc_GrowWithinHeadroom_ReturnsSamePointer(void)
{
	// Arrange
	void* pointer = ym_malloc(4000);
	TEST_ASSERT_NOT_NULL(pointer);
	void* resized = ym_realloc(pointer, 10000);
	TEST_ASSERT_NOT_NULL(resized);
	for (size_t index = 0; index < 4000; index++)
		((unsigned char*)resized)[index] = (unsigned char)(index & 0xFF);

	// Act
	void* grown = ym_realloc(resized, 1024 * 1024);
	TEST_ASSERT_NOT_NULL(grown);
	void* grown_more = ym_realloc(grown, 3 * 1024 * 1024);

	// Assert
	TEST_ASSERT_EQUAL_PTR_MESSAGE(resized, grown, "grown in place");
	for (size_t index = 0; index < 4000; index++)
		TEST_ASSERT_EQUAL_INT_MESSAGE((int)(index & 0xFF), ((unsigned char*)grown)[index],
			"contents intact");
	TEST_ASSERT_EQUAL_PTR_MESSAGE(grown, grown_more, "grown in place again");
	ym_free(grown_more);
}

void test_Realloc_GrowBeyondHeadroom_MovesAndKeepsContents(void)
{
	// Arrange
	void* pointer = ym_malloc(4000);
	TEST_ASSERT_NOT_NULL(pointer);
	void* resized = ym_realloc(pointer, 10000);
	TEST_ASSERT_NOT_NULL(resized);
	resized = ym_realloc(resized, 1024 * 1024);
	TEST_ASSERT_NOT_NULL(resized);
	size_t old_usable = ym_usable_size(resized);
	for (size_t index = 0; index < old_usable; index += 4096)
		((unsigned char*)resized)[index] = (unsigned char)(index & 0xFF);

	// Act
	void* moved = ym_realloc(resized, 3 * YM_SEGMENT_SIZE);

	// Assert
	TEST_ASSERT_NOT_NULL(moved);
	TEST_ASSERT_NOT_EQUAL_MESSAGE(resized, moved, "block moved");
	for (size_t index = 0; index < old_usable; index += 4096)
		TEST_ASSERT_EQUAL_INT_MESSAGE((int)(index & 0xFF), ((unsigned char*)moved)[index],
			"pattern intact");
	ym_free(moved);
}

void test_Realloc_LargeShrink_StaysInPlace(void)
{
	// Arrange
	void* pointer = ym_malloc(4000);
	TEST_ASSERT_NOT_NULL(pointer);
	void* resized = ym_realloc(pointer, 10000);
	TEST_ASSERT_NOT_NULL(resized);
	resized = ym_realloc(resized, 1024 * 1024);
	TEST_ASSERT_NOT_NULL(resized);

	// Act
	void* shrunk = ym_realloc(resized, 300000);

	// Assert
	TEST_ASSERT_EQUAL_PTR_MESSAGE(resized, shrunk, "large shrink stays in place");
	ym_free(shrunk);
}

void test_PosixMemalign_InvalidAlignment_ReturnsEinval(void)
{
	// Arrange: a sentinel proves *result stays untouched on failure
	void* pointer = (void*)(uintptr_t)0x1234;
	const size_t invalid_alignments[] = { 3, 24, 4 };
	const size_t alignment_count = sizeof(invalid_alignments) / sizeof(invalid_alignments[0]);

	for (size_t index = 0; index < alignment_count; index++)
	{
		// Act
		int result = ym_posix_memalign(&pointer, invalid_alignments[index], 100);

		// Assert
		TEST_ASSERT_EQUAL_INT_MESSAGE(EINVAL, result, "alignment");
		TEST_ASSERT_EQUAL_PTR_MESSAGE((void*)(uintptr_t)0x1234, pointer, "result untouched");
	}
}

void test_PosixMemalign_EveryPowerOfTwoUpToOneMebibyte_ReturnsAlignedWritableBlock(void)
{
	static const size_t sizes[] = { 1, 100, 5000, 70000, 300000 };
	const size_t size_count = sizeof(sizes) / sizeof(sizes[0]);

	for (size_t alignment = 8; alignment <= 1024 * 1024; alignment *= 2)
	{
		for (size_t index = 0; index < size_count; index++)
		{
			size_t size = sizes[index];

			// Act
			void* pointer = NULL;
			int result = ym_posix_memalign(&pointer, alignment, size);

			// Assert
			TEST_ASSERT_EQUAL_INT_MESSAGE(0, result, "alignment");
			TEST_ASSERT_NOT_NULL_MESSAGE(pointer, "alignment");
			TEST_ASSERT_EQUAL_UINT64_MESSAGE(0, (uintptr_t)pointer % alignment, "alignment");
			TEST_ASSERT_TRUE_MESSAGE(ym_usable_size(pointer) >= size, "usable size");
			memset(pointer, 0x5A, size);
			unsigned char* bytes = pointer;
			TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x5A, bytes[size - 1], "last byte");
			ym_free(pointer);
		}
	}

	/* The large-path allocations above fill the process-wide large cache;
	 * empty it so later tests in this suite start from a clean cache. */
	ym_large_cache_flush();
}

void test_PosixMemalign_SegmentSizedAlignment_ReturnsEnomem(void)
{
	// Arrange
	void* pointer = NULL;

	// Act
	int result = ym_posix_memalign(&pointer, YM_SEGMENT_SIZE, 100);

	// Assert: documented limitation, alignment at or above the segment size
	TEST_ASSERT_EQUAL_INT(ENOMEM, result);
	TEST_ASSERT_NULL(pointer);
}

void test_AlignedAlloc_NotPowerOfTwo_ReturnsNullWithEinval(void)
{
	const size_t invalid_alignments[] = { 3, 24, 0 };
	const size_t alignment_count = sizeof(invalid_alignments) / sizeof(invalid_alignments[0]);

	for (size_t index = 0; index < alignment_count; index++)
	{
		// Arrange
		errno = 0;

		// Act
		void* pointer = ym_aligned_alloc(invalid_alignments[index], 100);

		// Assert
		TEST_ASSERT_NULL_MESSAGE(pointer, "alignment");
		TEST_ASSERT_EQUAL_INT_MESSAGE(EINVAL, errno, "alignment");
	}
}

void test_Memalign_SmallAlignment_IsRaisedAndAligned(void)
{
	// Act
	void* pointer = ym_memalign(2, 10);

	// Assert: alignment 2 is raised to sizeof(void*), so the block is 8-aligned
	TEST_ASSERT_NOT_NULL(pointer);
	TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)pointer & 7);
	memset(pointer, 0x5A, 10);
	ym_free(pointer);
}

void test_Valloc_Size_IsPageAligned(void)
{
	// Arrange
	const size_t page_size = ym_os_page_size();

	// Act
	void* pointer = ym_valloc(12345);

	// Assert
	TEST_ASSERT_NOT_NULL(pointer);
	TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)pointer % page_size);
	TEST_ASSERT_TRUE(ym_usable_size(pointer) >= 12345);
	memset(pointer, 0x5A, 12345);
	ym_free(pointer);
}

void test_Collect_AfterFreeingManyBlocks_ReleasesSegmentsBeyondCache(void)
{
	/* The test thread's own heap still carries segments from earlier tests
	 * in this process, so the collect runs on a fresh heap bound to this
	 * thread; the old heap goes back afterwards. */
	ym_heap_library_initialize();
	ym_heap_t* previous_heap = ym_heap_thread();
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);
	ym_thread_slot_set(heap);

	/* Arrange: 4096 blocks of 8192 bytes */
	enum { block_count = 4096 };
	void** pointers = malloc((size_t)block_count * sizeof(void*));
	TEST_ASSERT_NOT_NULL(pointers);
	for (int index = 0; index < block_count; index++)
	{
		pointers[index] = ym_malloc(8192);
		TEST_ASSERT_NOT_NULL(pointers[index]);
	}

	/* Act: free everything, then collect */
	for (int index = 0; index < block_count; index++)
		ym_free(pointers[index]);
	ym_collect();

	/* Assert: the segment list is bounded by the cache plus the segment of
	 * the one active slab that survives the frees */
	unsigned segment_count = 0;
	for (ym_segment_t* segment = heap->segments; segment != NULL; segment = segment->next)
		segment_count++;
	TEST_ASSERT_TRUE_MESSAGE(segment_count <= YM_SEGMENT_CACHE + 1,
		"ym_collect releases segments beyond the cache");

	/* malloc and free still work after the collect */
	void* pointer = ym_malloc(8192);
	TEST_ASSERT_NOT_NULL(pointer);
	memset(pointer, 0x5A, 8192);
	ym_free(pointer);

	free(pointers);
	ym_thread_slot_set(previous_heap == &ym_empty_heap ? NULL : previous_heap);
	ym_heap_destroy_for_tests(heap);
}

void run_ymalloc_tests(void)
{
	RUN_TEST(test_Malloc_EverySmallSize_ReturnsWritableAlignedMemory);
	RUN_TEST(test_Malloc_Zero_ReturnsNonNull);
	RUN_TEST(test_Malloc_MediumSizes_ReturnWritableSixteenByteAlignedMemory);
	RUN_TEST(test_Malloc_ManyMediumBlocks_AreDistinctAndDoNotOverlap);
	RUN_TEST(test_Free_MediumBlockThenMalloc_ReusesSpan);
	RUN_TEST(test_Malloc_AboveMediumMaximum_ReturnsLargeRegion);
	RUN_TEST(test_Free_Null_DoesNothing);
	RUN_TEST(test_MallocFree_SameSize_ReusesBlock);
	RUN_TEST(test_Malloc_ManyObjects_AllDistinctAndNonOverlapping);
	RUN_TEST(test_Malloc_FillManySlabs_FreeAll_SlabsRetiredExceptOne);
	RUN_TEST(test_Malloc_SlabFull_MovesToFullListAndBackOnFree);
	RUN_TEST(test_Free_FromOtherThread_IsCollectedByOwner);
	RUN_TEST(test_Free_FromOtherThreadIntoFullSlab_NotifiesOwner);
	RUN_TEST(test_ThreadExit_HeapReturnsToPoolAndIsReused);
	RUN_TEST(test_RemoteFree_BatchBelowLimit_StaysInFreeingThreadUntilFlush);
	RUN_TEST(test_RemoteFree_ReachingBatchLimit_FlushesAutomatically);
	RUN_TEST(test_RemoteFree_TwoSlabsSameEntry_EvictionFlushesFirst);
	RUN_TEST(test_RemoteFree_ThreadExitWithPendingBatch_FlushesOnExit);
	RUN_TEST(test_UsableSize_Null_ReturnsZero);
	RUN_TEST(test_UsableSize_SmallAndMediumSizes_ReturnsClassSize);
	RUN_TEST(test_UsableSize_LargeSize_IsAtLeastRequestedAndPageRounded);
	RUN_TEST(test_Calloc_SmallBlockReused_IsZeroed);
	RUN_TEST(test_Calloc_MediumBlockReused_IsZeroed);
	RUN_TEST(test_Calloc_LargeRegionFromCache_IsZeroed);
	RUN_TEST(test_Calloc_Overflow_ReturnsNullAndSetsEnomem);
	RUN_TEST(test_Calloc_ZeroCount_ReturnsFreeablePointer);
	RUN_TEST(test_Malloc_ImpossibleSize_ReturnsNullAndSetsEnomem);
	RUN_TEST(test_Realloc_NullPointer_BehavesLikeMalloc);
	RUN_TEST(test_Realloc_ZeroSize_FreesAndReturnsMinimumBlock);
	RUN_TEST(test_Realloc_ShrinkWithinHalfOfUsable_ReturnsSamePointer);
	RUN_TEST(test_Realloc_ShrinkBelowHalf_MovesAndKeepsPrefix);
	RUN_TEST(test_Realloc_GrowAcrossSmallMediumAndLarge_PreservesContents);
	RUN_TEST(test_Realloc_ImpossibleSize_ReturnsNullAndKeepsOriginal);
	RUN_TEST(test_Realloc_PointerFromOtherThread_Works);
	RUN_TEST(test_Realloc_GrowPastSmallClasses_MovesToHeadroomRegion);
	RUN_TEST(test_Realloc_GrowWithinHeadroom_ReturnsSamePointer);
	RUN_TEST(test_Realloc_GrowBeyondHeadroom_MovesAndKeepsContents);
	RUN_TEST(test_Realloc_LargeShrink_StaysInPlace);
	RUN_TEST(test_PosixMemalign_InvalidAlignment_ReturnsEinval);
	RUN_TEST(test_PosixMemalign_EveryPowerOfTwoUpToOneMebibyte_ReturnsAlignedWritableBlock);
	RUN_TEST(test_PosixMemalign_SegmentSizedAlignment_ReturnsEnomem);
	RUN_TEST(test_AlignedAlloc_NotPowerOfTwo_ReturnsNullWithEinval);
	RUN_TEST(test_Memalign_SmallAlignment_IsRaisedAndAligned);
	RUN_TEST(test_Valloc_Size_IsPageAligned);
	RUN_TEST(test_Collect_AfterFreeingManyBlocks_ReleasesSegmentsBeyondCache);
}