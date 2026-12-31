#include "unity/unity.h"

#include "ymalloc.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "heap.h"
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

void test_Malloc_AboveSmallMaximum_ReturnsNull(void)
{
	// Act
	void* pointer = ym_malloc(8193);

	// Assert
	TEST_ASSERT_NULL(pointer);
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
	ym_free(second);
	void* third = ym_malloc(8192);

	// Assert: the freed block comes back
	TEST_ASSERT_EQUAL_PTR(second, third);

	ym_free(first);
	ym_free(third);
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
	void* pointers[9];

	// Act: nine 8192-byte objects; one slab holds exactly eight
	for (int index = 0; index < 9; index++)
	{
		pointers[index] = ym_malloc(8192);
		TEST_ASSERT_NOT_NULL(pointers[index]);
	}
	ym_heap_t* heap = ym_heap_thread();
	ym_slab_t* first = ym_slab_of(ym_segment_of(pointers[0]), pointers[0]);

	// Assert: the first slab is full and on the full list
	TEST_ASSERT_EQUAL_UINT(1, first->in_full);
	TEST_ASSERT_EQUAL_PTR(first, heap->queues[class_index].full);

	// Act: a local free brings the slab back
	ym_free(pointers[0]);

	// Assert
	TEST_ASSERT_EQUAL_UINT(0, first->in_full);
	TEST_ASSERT_EQUAL_PTR(first, heap->queues[class_index].active);

	// Act: free the rest so the heap stays clean for later tests
	for (int index = 1; index < 9; index++)
		ym_free(pointers[index]);
}

/* Result passed out of the worker threads; Unity asserts must run on the
 * main thread, so the workers record facts and the test asserts them. */
typedef struct ym_remote_free_result_s
{
	void* pointers[8];
	int same_slab;
	int sets_equal;
} ym_remote_free_result_t;

typedef struct ym_notify_result_s
{
	void* pointers[10];
	void* target;
	void* reused;
} ym_notify_result_t;

typedef struct ym_heap_reuse_result_s
{
	ym_heap_t* heap;
} ym_heap_reuse_result_t;

static void* free_eight_pointers_thread(void* argument)
{
	void** pointers = (void**)argument;
	for (int index = 0; index < 8; index++)
		ym_free(pointers[index]);
	return NULL;
}

/* Runs the whole remote-free exchange in a worker thread so it starts from
 * a fresh heap; the worker frees everything before exiting so the heap
 * returns to the pool empty. */
static void* remote_free_owner_thread(void* argument)
{
	ym_remote_free_result_t* result = argument;

	// Allocate eight 8192-byte objects: one slab holds exactly eight
	for (int index = 0; index < 8; index++)
	{
		result->pointers[index] = ym_malloc(8192);
		if (result->pointers[index] == NULL)
			return NULL;
	}

	// Record whether all eight share one slab
	ym_slab_t* slab = ym_slab_of(ym_segment_of(result->pointers[0]), result->pointers[0]);
	result->same_slab = 1;
	for (int index = 1; index < 8; index++)
	{
		ym_slab_t* other = ym_slab_of(ym_segment_of(result->pointers[index]), result->pointers[index]);
		if (other != slab)
		{
			result->same_slab = 0;
			break;
		}
	}

	// Another thread frees all eight
	pthread_t free_thread;
	pthread_create(&free_thread, NULL, free_eight_pointers_thread, result->pointers);
	pthread_join(free_thread, NULL);

	// Allocate again and compare the two sets of pointers
	void* second[8];
	for (int index = 0; index < 8; index++)
		second[index] = ym_malloc(8192);

	uintptr_t first_sorted[8];
	uintptr_t second_sorted[8];
	for (int index = 0; index < 8; index++)
	{
		first_sorted[index] = (uintptr_t)result->pointers[index];
		second_sorted[index] = (uintptr_t)second[index];
	}
	qsort(first_sorted, 8, sizeof(uintptr_t), compare_uintptr_ascending);
	qsort(second_sorted, 8, sizeof(uintptr_t), compare_uintptr_ascending);
	result->sets_equal = 1;
	for (int index = 0; index < 8; index++)
	{
		if (first_sorted[index] != second_sorted[index])
		{
			result->sets_equal = 0;
			break;
		}
	}

	// Free everything so the heap returns to the pool empty
	for (int index = 0; index < 8; index++)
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

	// Allocate ten 8192-byte objects; the first slab is full after eight
	for (int index = 0; index < 10; index++)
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
	for (int index = 1; index < 10; index++)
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

void run_ymalloc_tests(void)
{
	RUN_TEST(test_Malloc_EverySmallSize_ReturnsWritableAlignedMemory);
	RUN_TEST(test_Malloc_Zero_ReturnsNonNull);
	RUN_TEST(test_Malloc_AboveSmallMaximum_ReturnsNull);
	RUN_TEST(test_Free_Null_DoesNothing);
	RUN_TEST(test_MallocFree_SameSize_ReusesBlock);
	RUN_TEST(test_Malloc_ManyObjects_AllDistinctAndNonOverlapping);
	RUN_TEST(test_Malloc_FillManySlabs_FreeAll_SlabsRetiredExceptOne);
	RUN_TEST(test_Malloc_SlabFull_MovesToFullListAndBackOnFree);
	RUN_TEST(test_Free_FromOtherThread_IsCollectedByOwner);
	RUN_TEST(test_Free_FromOtherThreadIntoFullSlab_NotifiesOwner);
	RUN_TEST(test_ThreadExit_HeapReturnsToPoolAndIsReused);
}