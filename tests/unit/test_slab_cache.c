#include "unity/unity.h"
#include "slab_cache.h"
#include "slab.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PAGE_SIZE ((size_t)sysconf(_SC_PAGESIZE))

static int constructor_call_count = 0;
static int destructor_call_count = 0;

typedef struct test_object_s
{
    int id;
    int initialized;
    char data[56];
} test_object_t;

void test_object_constructor(void* obj, size_t size)
{
    (void)size;
    test_object_t* test_obj = (test_object_t*)obj;
    test_obj->id = constructor_call_count;
    test_obj->initialized = 1;
    memset(test_obj->data, 0, sizeof(test_obj->data));
    constructor_call_count++;
}

void test_object_destructor(void* obj, size_t size)
{
    (void)size;
    test_object_t* test_obj = (test_object_t*)obj;
    test_obj->initialized = 0;
    destructor_call_count++;
}

void slab_cache_setUp(void)
{
    constructor_call_count = 0;
    destructor_call_count = 0;
}

void slab_cache_tearDown(void)
{
}

// ============================================================================
// Cache Lifecycle Tests
// ============================================================================

void test_CacheCreate_WithValidParams_ReturnsNonNull(void)
{
    // Arrange & Act
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);

    // Assert
    TEST_ASSERT_NOT_NULL(cache);
    TEST_ASSERT_EQUAL_STRING("test_cache", cache->name);
    TEST_ASSERT_EQUAL(PAGE_SIZE, cache->page_size);
    TEST_ASSERT_EQUAL(64, cache->object_size);
    TEST_ASSERT_EQUAL(0, cache->align);
    TEST_ASSERT_NULL(cache->constructor);
    TEST_ASSERT_NULL(cache->destructor);

    slab_cache_destroy(cache);
}

void test_CacheCreate_PreallocatesOneSlab(void)
{
    // Arrange & Act
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);

    // Assert
    TEST_ASSERT_NOT_NULL(cache->empty_slabs);
    TEST_ASSERT_NULL(cache->partial_slabs);
    TEST_ASSERT_NULL(cache->full_slabs);

    slab_cache_destroy(cache);
}

void test_CacheCreate_WithConstructor_CallsConstructorForAllChunks(void)
{
    // Arrange & Act
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);

    // Assert
    TEST_ASSERT_GREATER_THAN(0, constructor_call_count);
    TEST_ASSERT_EQUAL(0, constructor_call_count % cache->total_chunks);

    slab_cache_destroy(cache);
}

void test_CacheDestroy_WithDestructor_CallsDestructorForAllChunks(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);
    int constructor_calls_at_create = constructor_call_count;

    // Act
    slab_cache_destroy(cache);

    // Assert
    TEST_ASSERT_EQUAL(constructor_calls_at_create, destructor_call_count);
}

void test_CacheCreate_WithPageSizeBelowSystemPage_UsesSystemPageSize(void)
{
	// Arrange
	size_t system_page_size = (size_t)sysconf(_SC_PAGESIZE);

	// Act
	slab_cache_t* cache = slab_cache_create("test_cache", 4096, 64, 0, NULL, NULL);

	// Assert
	TEST_ASSERT_NOT_NULL(cache);
	TEST_ASSERT_EQUAL(system_page_size, cache->page_size);
	TEST_ASSERT_EQUAL(0, cache->slab_size % system_page_size);

	slab_cache_destroy(cache);
}

// ============================================================================
// Basic Alloc/Free Tests
// ============================================================================

void test_Alloc_SingleAllocation_ReturnsNonNull(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);

    // Act
    void* obj = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(obj);

    slab_cache_destroy(cache);
}

void test_Alloc_SingleAllocation_IncrementsRefcount(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    slab_t* slab = cache->empty_slabs;

    // Act
    slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL(1, slab->refcnt);

    slab_cache_destroy(cache);
}

void test_Free_AfterAlloc_DecrementsRefcount(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    slab_t* slab = cache->empty_slabs;

    // Act
    void* obj = slab_cache_alloc(cache);
    slab_cache_free(cache, obj);

    // Assert
    TEST_ASSERT_EQUAL(0, slab->refcnt);

    slab_cache_destroy(cache);
}

void test_Alloc_AfterFree_ReusesSameMemory(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);

    // Act
    void* obj1 = slab_cache_alloc(cache);
    slab_cache_free(cache, obj1);
    void* obj2 = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL_PTR(obj1, obj2);

    slab_cache_destroy(cache);
}

void test_Alloc_MultipleAllocations_ReturnsDifferentPointers(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);

    // Act
    void* obj1 = slab_cache_alloc(cache);
    void* obj2 = slab_cache_alloc(cache);
    void* obj3 = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_EQUAL(obj1, obj2);
    TEST_ASSERT_NOT_EQUAL(obj2, obj3);
    TEST_ASSERT_NOT_EQUAL(obj1, obj3);

    slab_cache_destroy(cache);
}

void test_Alloc_CanWriteToAllocatedMemory(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    char* obj = (char*)slab_cache_alloc(cache);

    // Act
    memset(obj, 0xAB, 64);

    // Assert
    for (int i = 0; i < 64; i++)
        TEST_ASSERT_EQUAL_HEX8(0xAB, (unsigned char)obj[i]);

    slab_cache_destroy(cache);
}

// ============================================================================
// Multiple Allocations Tests
// ============================================================================

void test_Alloc_FillOneSlab_AllSucceed(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    int total_chunks = cache->total_chunks;
    void** objects = malloc(total_chunks * sizeof(void*));

    // Act & Assert
    for (int i = 0; i < total_chunks; i++)
    {
        objects[i] = slab_cache_alloc(cache);
        TEST_ASSERT_NOT_NULL(objects[i]);
    }

    free(objects);
    slab_cache_destroy(cache);
}

void test_Alloc_ExceedOneSlab_TriggersGrowth(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    int total_chunks = cache->total_chunks;
    void** objects = malloc((total_chunks + 1) * sizeof(void*));
    for (int i = 0; i < total_chunks; i++)
        objects[i] = slab_cache_alloc(cache);

    // Act
    objects[total_chunks] = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(objects[total_chunks]);

    free(objects);
    slab_cache_destroy(cache);
}

void test_Alloc_FillMultipleSlabs_AllSucceed(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    int total_chunks = cache->total_chunks;
    int num_objects = total_chunks * 3;
    void** objects = malloc(num_objects * sizeof(void*));

    // Act & Assert
    for (int i = 0; i < num_objects; i++)
    {
        objects[i] = slab_cache_alloc(cache);
        TEST_ASSERT_NOT_NULL(objects[i]);
    }

    free(objects);
    slab_cache_destroy(cache);
}

// ============================================================================
// Slab List Transition Tests
// ============================================================================

void test_Alloc_FirstAllocation_MovesSlabToPartial(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    TEST_ASSERT_NOT_NULL(cache->empty_slabs);
    TEST_ASSERT_NULL(cache->partial_slabs);

    // Act
    slab_cache_alloc(cache);

    // Assert - one slab moved to partial, others remain empty (batch allocation)
    TEST_ASSERT_NOT_NULL(cache->partial_slabs);

    slab_cache_destroy(cache);
}

void test_Alloc_FillSlab_MovesSlabToFull(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    int total_chunks = cache->total_chunks;

    // Act
    for (int i = 0; i < total_chunks; i++)
        slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(cache->full_slabs);

    slab_cache_destroy(cache);
}

void test_Free_FromFullSlab_MovesSlabToPartial(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    int total_chunks = cache->total_chunks;
    void** objects = malloc(total_chunks * sizeof(void*));
    for (int i = 0; i < total_chunks; i++)
        objects[i] = slab_cache_alloc(cache);
    TEST_ASSERT_NOT_NULL(cache->full_slabs);

    // Act
    slab_cache_free(cache, objects[0]);

    // Assert
    TEST_ASSERT_NULL(cache->full_slabs);
    TEST_ASSERT_NOT_NULL(cache->partial_slabs);

    free(objects);
    slab_cache_destroy(cache);
}

void test_Free_AllFromPartialSlab_MovesSlabToEmpty(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    void* obj1 = slab_cache_alloc(cache);
    void* obj2 = slab_cache_alloc(cache);
    TEST_ASSERT_NOT_NULL(cache->partial_slabs);

    // Act
    slab_cache_free(cache, obj1);
    slab_cache_free(cache, obj2);

    // Assert
    TEST_ASSERT_NULL(cache->partial_slabs);
    TEST_ASSERT_NOT_NULL(cache->empty_slabs);

    slab_cache_destroy(cache);
}

// ============================================================================
// Alignment Tests
// ============================================================================

void test_Alloc_WithAlignment16_ReturnsAlignedPointer(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 32, 16, NULL, NULL);

    // Act
    void* obj = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL(0, (uintptr_t)obj % 16);

    slab_cache_destroy(cache);
}

void test_Alloc_WithAlignment64_ReturnsAlignedPointer(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 32, 64, NULL, NULL);

    // Act
    void* obj = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL(0, (uintptr_t)obj % 64);

    slab_cache_destroy(cache);
}

void test_Alloc_WithAlignment_MultipleAllocationsAllAligned(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 32, 64, NULL, NULL);

    // Act & Assert
    for (int i = 0; i < 10; i++)
    {
        void* obj = slab_cache_alloc(cache);
        TEST_ASSERT_EQUAL(0, (uintptr_t)obj % 64);
    }

    slab_cache_destroy(cache);
}

void test_Alloc_WithAlignmentLargerThanObject_Works(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 16, 64, NULL, NULL);

    // Act
    void* obj1 = slab_cache_alloc(cache);
    void* obj2 = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL(0, (uintptr_t)obj1 % 64);
    TEST_ASSERT_EQUAL(0, (uintptr_t)obj2 % 64);
    TEST_ASSERT_EQUAL(64, (uintptr_t)obj2 - (uintptr_t)obj1);

    slab_cache_destroy(cache);
}

void test_Alloc_WithNoAlignment_StillWorks(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 37, 0, NULL, NULL);

    // Act
    void* obj1 = slab_cache_alloc(cache);
    void* obj2 = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(obj1);
    TEST_ASSERT_NOT_NULL(obj2);
    TEST_ASSERT_NOT_EQUAL(obj1, obj2);

    slab_cache_destroy(cache);
}

// ============================================================================
// Edge Case Tests
// ============================================================================

void test_Reap_WithEmptySlabs_FreesSlabs(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    void* obj = slab_cache_alloc(cache);
    slab_cache_free(cache, obj);
    TEST_ASSERT_NOT_NULL(cache->empty_slabs);

    // Act
    slab_cache_reap(cache);

    // Assert
    TEST_ASSERT_NULL(cache->empty_slabs);

    slab_cache_destroy(cache);
}

void test_Reap_DoesNotFreePartialSlabs(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    slab_cache_alloc(cache);
    TEST_ASSERT_NOT_NULL(cache->partial_slabs);

    // Act
    slab_cache_reap(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(cache->partial_slabs);

    slab_cache_destroy(cache);
}

void test_Alloc_AfterReap_GrowsNewSlab(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    void* obj = slab_cache_alloc(cache);
    slab_cache_free(cache, obj);
    slab_cache_reap(cache);
    TEST_ASSERT_NULL(cache->empty_slabs);

    // Act
    obj = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(obj);

    slab_cache_destroy(cache);
}

void test_FreeAll_ThenReallocAll_Works(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 64, 0, NULL, NULL);
    int total_chunks = cache->total_chunks;
    void** objects = malloc(total_chunks * sizeof(void*));
    for (int i = 0; i < total_chunks; i++)
        objects[i] = slab_cache_alloc(cache);
    for (int i = 0; i < total_chunks; i++)
        slab_cache_free(cache, objects[i]);

    // Act & Assert
    for (int i = 0; i < total_chunks; i++)
    {
        objects[i] = slab_cache_alloc(cache);
        TEST_ASSERT_NOT_NULL(objects[i]);
    }

    free(objects);
    slab_cache_destroy(cache);
}

void test_SmallObjectSize_Works(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 4, 0, NULL, NULL);

    // Act
    void* obj = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(obj);

    slab_cache_destroy(cache);
}

void test_LargeObjectSize_Works(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, 1024, 0, NULL, NULL);
    TEST_ASSERT_GREATER_THAN(0, cache->total_chunks);

    // Act
    void* obj1 = slab_cache_alloc(cache);
    void* obj2 = slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_NOT_NULL(obj1);
    TEST_ASSERT_NOT_NULL(obj2);

    slab_cache_destroy(cache);
}

// ============================================================================
// Constructor/Destructor Tests
// ============================================================================

void test_Constructor_CalledOnSlabCreation(void)
{
    // Arrange
    constructor_call_count = 0;

    // Act
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);

    // Assert
    TEST_ASSERT_GREATER_THAN(0, constructor_call_count);
    TEST_ASSERT_EQUAL(0, constructor_call_count % cache->total_chunks);

    slab_cache_destroy(cache);
}

void test_Constructor_NotCalledOnAlloc(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);
    int count_after_create = constructor_call_count;

    // Act
    slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL(count_after_create, constructor_call_count);

    slab_cache_destroy(cache);
}

void test_Constructor_ObjectIsInitialized(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);

    // Act
    test_object_t* obj = (test_object_t*)slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL(1, obj->initialized);

    slab_cache_destroy(cache);
}

void test_Destructor_CalledOnSlabDestruction(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);
    int constructor_calls_at_create = constructor_call_count;
    destructor_call_count = 0;

    // Act
    slab_cache_destroy(cache);

    // Assert
    TEST_ASSERT_EQUAL(constructor_calls_at_create, destructor_call_count);
}

void test_Destructor_NotCalledOnFree(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);
    destructor_call_count = 0;
    void* obj = slab_cache_alloc(cache);

    // Act
    slab_cache_free(cache, obj);

    // Assert
    TEST_ASSERT_EQUAL(0, destructor_call_count);

    slab_cache_destroy(cache);
}

void test_Constructor_CalledOnSlabGrowth(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);
    int count_after_create = constructor_call_count;

    int allocs_needed = count_after_create + 1;
    for (int i = 0; i < allocs_needed; i++)
        slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_GREATER_THAN(count_after_create, constructor_call_count);

    slab_cache_destroy(cache);
}

void test_ObjectState_PreservedAcrossAllocFree(void)
{
    // Arrange
    slab_cache_t* cache = slab_cache_create("test_cache", PAGE_SIZE, sizeof(test_object_t), 0,
                                             test_object_constructor, test_object_destructor);
    test_object_t* obj = (test_object_t*)slab_cache_alloc(cache);
    obj->id = 9999;

    // Act
    slab_cache_free(cache, obj);
    test_object_t* obj2 = (test_object_t*)slab_cache_alloc(cache);

    // Assert
    TEST_ASSERT_EQUAL(9999, obj2->id);

    slab_cache_destroy(cache);
}

void run_slab_cache_tests(void)
{
    RUN_TEST(test_CacheCreate_WithValidParams_ReturnsNonNull);
    RUN_TEST(test_CacheCreate_PreallocatesOneSlab);
    RUN_TEST(test_CacheCreate_WithConstructor_CallsConstructorForAllChunks);
    RUN_TEST(test_CacheDestroy_WithDestructor_CallsDestructorForAllChunks);
    RUN_TEST(test_CacheCreate_WithPageSizeBelowSystemPage_UsesSystemPageSize);

    RUN_TEST(test_Alloc_SingleAllocation_ReturnsNonNull);
    RUN_TEST(test_Alloc_SingleAllocation_IncrementsRefcount);
    RUN_TEST(test_Free_AfterAlloc_DecrementsRefcount);
    RUN_TEST(test_Alloc_AfterFree_ReusesSameMemory);
    RUN_TEST(test_Alloc_MultipleAllocations_ReturnsDifferentPointers);
    RUN_TEST(test_Alloc_CanWriteToAllocatedMemory);

    RUN_TEST(test_Alloc_FillOneSlab_AllSucceed);
    RUN_TEST(test_Alloc_ExceedOneSlab_TriggersGrowth);
    RUN_TEST(test_Alloc_FillMultipleSlabs_AllSucceed);

    RUN_TEST(test_Alloc_FirstAllocation_MovesSlabToPartial);
    RUN_TEST(test_Alloc_FillSlab_MovesSlabToFull);
    RUN_TEST(test_Free_FromFullSlab_MovesSlabToPartial);
    RUN_TEST(test_Free_AllFromPartialSlab_MovesSlabToEmpty);

    RUN_TEST(test_Alloc_WithAlignment16_ReturnsAlignedPointer);
    RUN_TEST(test_Alloc_WithAlignment64_ReturnsAlignedPointer);
    RUN_TEST(test_Alloc_WithAlignment_MultipleAllocationsAllAligned);
    RUN_TEST(test_Alloc_WithAlignmentLargerThanObject_Works);
    RUN_TEST(test_Alloc_WithNoAlignment_StillWorks);

    RUN_TEST(test_Reap_WithEmptySlabs_FreesSlabs);
    RUN_TEST(test_Reap_DoesNotFreePartialSlabs);
    RUN_TEST(test_Alloc_AfterReap_GrowsNewSlab);
    RUN_TEST(test_FreeAll_ThenReallocAll_Works);
    RUN_TEST(test_SmallObjectSize_Works);
    RUN_TEST(test_LargeObjectSize_Works);

    RUN_TEST(test_Constructor_CalledOnSlabCreation);
    RUN_TEST(test_Constructor_NotCalledOnAlloc);
    RUN_TEST(test_Constructor_ObjectIsInitialized);
    RUN_TEST(test_Destructor_CalledOnSlabDestruction);
    RUN_TEST(test_Destructor_NotCalledOnFree);
    RUN_TEST(test_Constructor_CalledOnSlabGrowth);
    RUN_TEST(test_ObjectState_PreservedAcrossAllocFree);
}
