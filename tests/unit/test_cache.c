#include "unity/unity.h"

#include "ymalloc.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cache.h"
#include "heap.h"
#include "size_class.h"

/* Tests for the fixed-size cache API (src/cache.c). System malloc is used
 * only for test bookkeeping arrays, never to exercise the allocator. */

void cache_setUp(void)
{
	ym_heap_library_initialize();
}

static int g_constructorCount;
static int g_destructorCount;

static void testConstructorFillC0(void* object, size_t size)
{
	g_constructorCount++;
	memset(object, 0xC0, size);
}

static void testDestructorCount(void* object, size_t size)
{
	(void)object;
	(void)size;
	g_destructorCount++;
}

static size_t count_in_use_cache_descriptors(void)
{
	size_t count = 0;
	for (unsigned index = YM_CACHE_CLASS_FIRST; index < YM_CLASS_LIMIT; index++)
	{
		if (ym_class_descriptors[index].in_use != 0)
			count++;
	}
	return count;
}

static int compare_uintptr_ascending(const void* left, const void* right)
{
	uintptr_t left_value = *(const uintptr_t*)left;
	uintptr_t right_value = *(const uintptr_t*)right;
	return (left_value > right_value) - (left_value < right_value);
}

void test_CacheCreate_FirstCache_UsesClassIndexAfterAllSizeClasses(void)
{
	// Arrange: object_size 24, align 8, no constructor or destructor
	// Act
	ym_cache_t* cache = ym_cache_create("first-index", 24, 8, NULL, NULL);

	// Assert: the first cache class sits after every size class
	TEST_ASSERT_NOT_NULL(cache);
	TEST_ASSERT_EQUAL_UINT(YM_SIZE_CLASS_COUNT, YM_CACHE_CLASS_FIRST);
	TEST_ASSERT_TRUE(((const struct ym_cache_s*)cache)->class_index >= YM_CACHE_CLASS_FIRST);
	ym_cache_destroy(cache);
}

void test_CacheCreate_ValidParameters_ReturnsCache(void)
{
	// Arrange
	g_constructorCount = 0;
	g_destructorCount = 0;

	// Act
	ym_cache_t* cache = ym_cache_create("basic", 64, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NOT_NULL(cache);
	void* object = ym_cache_alloc(cache);
	TEST_ASSERT_NOT_NULL(object);
	ym_cache_free(cache, object);
	ym_cache_destroy(cache);
}

void test_CacheName_StoredAndTruncatedAt31Characters(void)
{
	// Arrange
	const char* long_name = "abcdefghijklmnopqrstuvwxyz0123456789-extra";

	// Act
	ym_cache_t* cache = ym_cache_create(long_name, 16, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NOT_NULL(cache);
	const char* stored = ym_cache_name(cache);
	TEST_ASSERT_NOT_NULL(stored);
	TEST_ASSERT_EQUAL_UINT(31, strlen(stored));
	TEST_ASSERT_EQUAL_MEMORY(long_name, stored, 31);
	ym_cache_destroy(cache);
}

void test_CacheCreate_NullName_ReturnsNull(void)
{
	// Act
	ym_cache_t* cache = ym_cache_create(NULL, 16, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NULL(cache);
}

void test_CacheCreate_ZeroObjectSize_ReturnsNull(void)
{
	// Act
	ym_cache_t* cache = ym_cache_create("zero", 0, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NULL(cache);
}

void test_CacheCreate_AlignNotPowerOfTwo_ReturnsNull(void)
{
	// Act
	ym_cache_t* cache = ym_cache_create("align3", 16, 3, NULL, NULL);

	// Assert
	TEST_ASSERT_NULL(cache);
}

void test_CacheCreate_ObjectSizeTooLarge_ReturnsNull(void)
{
	// Act
	ym_cache_t* cache = ym_cache_create("huge", 9000, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NULL(cache);
}

void test_CacheAlloc_VariousAlignments_ReturnsAlignedObjects(void)
{
	const size_t alignments[] = { 64, 128, 4096 };

	for (size_t index = 0; index < sizeof(alignments) / sizeof(alignments[0]); index++)
	{
		size_t align = alignments[index];

		// Arrange
		ym_cache_t* cache = ym_cache_create("aligned", 100, align, NULL, NULL);
		TEST_ASSERT_NOT_NULL(cache);

		// Act and Assert
		for (int count = 0; count < 10; count++)
		{
			void* object = ym_cache_alloc(cache);
			TEST_ASSERT_NOT_NULL(object);
			TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)object & (align - 1));
			ym_cache_free(cache, object);
		}

		ym_cache_destroy(cache);
	}
}

void test_CacheAlloc_1000Objects_NoDuplicates(void)
{
	// Arrange
	ym_cache_t* cache = ym_cache_create("distinct", 32, 0, NULL, NULL);
	TEST_ASSERT_NOT_NULL(cache);
	void** pointers = malloc(1000 * sizeof(void*));
	TEST_ASSERT_NOT_NULL(pointers);

	// Act
	for (int index = 0; index < 1000; index++)
	{
		pointers[index] = ym_cache_alloc(cache);
		TEST_ASSERT_NOT_NULL(pointers[index]);
	}
	qsort(pointers, 1000, sizeof(void*), compare_uintptr_ascending);

	// Assert
	for (int index = 1; index < 1000; index++)
		TEST_ASSERT_TRUE(pointers[index] != pointers[index - 1]);

	for (int index = 0; index < 1000; index++)
		ym_cache_free(cache, pointers[index]);
	free(pointers);
	ym_cache_destroy(cache);
}

void test_CacheConstructor_RunsOncePerCarvedObject_NotOnReuse(void)
{
	// Arrange
	g_constructorCount = 0;
	ym_cache_t* cache = ym_cache_create("ctor", 24, 0, testConstructorFillC0, NULL);
	TEST_ASSERT_NOT_NULL(cache);

	// Act: first alloc carves a batch and runs the constructor on each block
	void* first = ym_cache_alloc(cache);
	TEST_ASSERT_NOT_NULL(first);
	int count_after_first_alloc = g_constructorCount;
	TEST_ASSERT_TRUE(count_after_first_alloc > 0);
	for (size_t index = 0; index < 24; index++)
		TEST_ASSERT_EQUAL_UINT8(0xC0, ((const unsigned char*)first)[index]);

	ym_cache_free(cache, first);

	// Act: reuse must not run the constructor again
	void* second = ym_cache_alloc(cache);
	TEST_ASSERT_NOT_NULL(second);

	// Assert
	TEST_ASSERT_EQUAL_INT(count_after_first_alloc, g_constructorCount);
	for (size_t index = 0; index < 24; index++)
		TEST_ASSERT_EQUAL_UINT8(0xC0, ((const unsigned char*)second)[index]);

	ym_cache_free(cache, second);
	ym_cache_destroy(cache);
}

void test_CacheDestructor_RunsForEveryCarvedObject_OnReapAndDestroy(void)
{
	// Arrange
	g_destructorCount = 0;
	ym_cache_t* cache = ym_cache_create("dtor", 32, 0, NULL, testDestructorCount);
	TEST_ASSERT_NOT_NULL(cache);

	// Act: allocate and free five objects, then reap
	void* objects[5];
	for (int index = 0; index < 5; index++)
	{
		objects[index] = ym_cache_alloc(cache);
		TEST_ASSERT_NOT_NULL(objects[index]);
	}
	for (int index = 0; index < 5; index++)
		ym_cache_free(cache, objects[index]);
	ym_cache_reap(cache);

	// Assert: every carved block of the retired slab saw the destructor
	TEST_ASSERT_TRUE(g_destructorCount >= 5);
	int count_after_reap = g_destructorCount;

	// Act and Assert: destroy finds nothing left to retire
	ym_cache_destroy(cache);
	TEST_ASSERT_EQUAL_INT(count_after_reap, g_destructorCount);
}

void test_CacheReap_LiveObjects_KeepsSlabs(void)
{
	// Arrange
	g_destructorCount = 0;
	ym_cache_t* cache = ym_cache_create("live", 32, 0, NULL, testDestructorCount);
	TEST_ASSERT_NOT_NULL(cache);

	// Act: one object stays live across a reap
	void* object = ym_cache_alloc(cache);
	TEST_ASSERT_NOT_NULL(object);
	ym_cache_reap(cache);

	// Assert: the slab with a live object was not retired
	TEST_ASSERT_EQUAL_INT(0, g_destructorCount);

	ym_cache_free(cache, object);
	ym_cache_reap(cache);
	TEST_ASSERT_TRUE(g_destructorCount > 0);

	ym_cache_destroy(cache);
}

void test_CacheCreate_DestructorWithoutConstructor_Allowed(void)
{
	// Arrange
	g_destructorCount = 0;
	ym_cache_t* cache = ym_cache_create("dtor-only", 32, 0, NULL, testDestructorCount);
	TEST_ASSERT_NOT_NULL(cache);

	// Act
	void* object = ym_cache_alloc(cache);
	TEST_ASSERT_NOT_NULL(object);
	ym_cache_free(cache, object);
	ym_cache_reap(cache);

	// Assert
	TEST_ASSERT_TRUE(g_destructorCount > 0);
	ym_cache_destroy(cache);
}

void test_CacheCreate_256Caches_257thReturnsNull(void)
{
	// Arrange
	ym_cache_t* created[YM_CACHE_LIMIT];

	// Act and Assert: the whole table fills up
	for (int index = 0; index < YM_CACHE_LIMIT; index++)
	{
		created[index] = ym_cache_create("limit", 16, 0, NULL, NULL);
		TEST_ASSERT_NOT_NULL(created[index]);
	}
	TEST_ASSERT_NULL(ym_cache_create("overflow", 16, 0, NULL, NULL));

	// Act: freeing one slot makes room again
	for (int index = 0; index < YM_CACHE_LIMIT; index++)
		ym_cache_destroy(created[index]);
	ym_cache_t* after = ym_cache_create("after", 16, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NOT_NULL(after);
	ym_cache_destroy(after);
}

void test_CacheDestroy_ReusesClassIndex(void)
{
	// Arrange
	size_t count_before = count_in_use_cache_descriptors();

	// Act
	ym_cache_t* first = ym_cache_create("reuse", 16, 0, NULL, NULL);
	TEST_ASSERT_NOT_NULL(first);

	// Assert
	TEST_ASSERT_EQUAL_UINT64((uint64_t)(count_before + 1), (uint64_t)count_in_use_cache_descriptors());
	ym_cache_destroy(first);
	TEST_ASSERT_EQUAL_UINT64((uint64_t)count_before, (uint64_t)count_in_use_cache_descriptors());

	// Act: a new cache takes the freed slot
	ym_cache_t* second = ym_cache_create("reuse", 16, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NOT_NULL(second);
	TEST_ASSERT_EQUAL_UINT64((uint64_t)(count_before + 1), (uint64_t)count_in_use_cache_descriptors());
	void* object = ym_cache_alloc(second);
	TEST_ASSERT_NOT_NULL(object);
	ym_cache_free(second, object);
	ym_cache_destroy(second);
	TEST_ASSERT_EQUAL_UINT64((uint64_t)count_before, (uint64_t)count_in_use_cache_descriptors());
}

void test_CacheCreate_Align64Object40Constructor_Footprint64(void)
{
	// Arrange
	g_constructorCount = 0;
	ym_cache_t* cache = ym_cache_create("fp64", 40, 64, testConstructorFillC0, NULL);
	TEST_ASSERT_NOT_NULL(cache);
	const struct ym_cache_s* raw_cache = (const struct ym_cache_s*)cache;
	const ym_class_descriptor_t* descriptor = &ym_class_descriptors[raw_cache->class_index];

	// Assert: link_offset = round_up(40, 8) = 40, footprint = round_up(48, 64) = 64
	TEST_ASSERT_EQUAL_UINT32(40, descriptor->link_offset);
	TEST_ASSERT_EQUAL_UINT32(64, descriptor->object_size);
	TEST_ASSERT_EQUAL_UINT32(40, descriptor->constructed_size);

	// Act
	void* object = ym_cache_alloc(cache);
	TEST_ASSERT_NOT_NULL(object);

	// Assert: 64-aligned and the constructed bytes survived the free-list link
	TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)object & 63);
	for (size_t index = 0; index < 40; index++)
		TEST_ASSERT_EQUAL_UINT8(0xC0, ((const unsigned char*)object)[index]);

	ym_cache_free(cache, object);
	ym_cache_destroy(cache);
}

/* Bookkeeping for the remote-free half of the reap bounce test. */
static ym_cache_t* g_reapBounceCache;
static void* g_reapBounceObject;

static void* reapBounceRemoteThread(void* value)
{
	(void)value;
	ym_cache_free(g_reapBounceCache, g_reapBounceObject);
	ym_thread_flush();
	return NULL;
}

void test_CacheReap_FullSlabWithRemoteFree_ReturnsSlabToActiveList(void)
{
	// Arrange: object 1024 gives 64 objects per slab; 65 allocations push
	// the first slab onto the full list
	ym_cache_t* cache = ym_cache_create("reap-bounce", 1024, 0, NULL, NULL);
	TEST_ASSERT_NOT_NULL(cache);

	void* objects[65];
	for (int index = 0; index < 65; index++)
	{
		objects[index] = ym_cache_alloc(cache);
		TEST_ASSERT_NOT_NULL(objects[index]);
	}

	ym_slab_t* first_slab = ym_slab_of(ym_segment_of(objects[0]), objects[0]);
	TEST_ASSERT_EQUAL_INT(1, first_slab->in_full);

	// Act: another thread frees one object of the first slab and flushes
	g_reapBounceCache = cache;
	g_reapBounceObject = objects[0];
	pthread_t thread;
	TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, reapBounceRemoteThread, NULL));
	void* join_result;
	TEST_ASSERT_EQUAL_INT(0, pthread_join(thread, &join_result));

	ym_cache_reap(cache);

	// Assert: the slab left the full list and sits on the active list
	TEST_ASSERT_EQUAL_INT(0, first_slab->in_full);
	int on_active = 0;
	ym_heap_t* heap = ym_heap_thread();
	for (ym_slab_t* slab = heap->queues[first_slab->class_index].active; slab != NULL; slab = slab->next)
	{
		if (slab == first_slab)
			on_active = 1;
	}
	TEST_ASSERT_TRUE(on_active);

	/* objects[0] was freed by the remote thread; free the rest */
	for (int index = 1; index < 65; index++)
		ym_cache_free(cache, objects[index]);
	ym_cache_destroy(cache);
}

void run_cache_tests(void)
{
	RUN_TEST(test_CacheCreate_FirstCache_UsesClassIndexAfterAllSizeClasses);
	RUN_TEST(test_CacheCreate_ValidParameters_ReturnsCache);
	RUN_TEST(test_CacheName_StoredAndTruncatedAt31Characters);
	RUN_TEST(test_CacheCreate_NullName_ReturnsNull);
	RUN_TEST(test_CacheCreate_ZeroObjectSize_ReturnsNull);
	RUN_TEST(test_CacheCreate_AlignNotPowerOfTwo_ReturnsNull);
	RUN_TEST(test_CacheCreate_ObjectSizeTooLarge_ReturnsNull);
	RUN_TEST(test_CacheAlloc_VariousAlignments_ReturnsAlignedObjects);
	RUN_TEST(test_CacheAlloc_1000Objects_NoDuplicates);
	RUN_TEST(test_CacheConstructor_RunsOncePerCarvedObject_NotOnReuse);
	RUN_TEST(test_CacheDestructor_RunsForEveryCarvedObject_OnReapAndDestroy);
	RUN_TEST(test_CacheReap_LiveObjects_KeepsSlabs);
	RUN_TEST(test_CacheCreate_DestructorWithoutConstructor_Allowed);
	RUN_TEST(test_CacheCreate_256Caches_257thReturnsNull);
	RUN_TEST(test_CacheDestroy_ReusesClassIndex);
	RUN_TEST(test_CacheCreate_Align64Object40Constructor_Footprint64);
	RUN_TEST(test_CacheReap_FullSlabWithRemoteFree_ReturnsSlabToActiveList);
}