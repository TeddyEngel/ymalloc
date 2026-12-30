#include "unity/unity.h"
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
    int value;
    char padding[60];
} test_object_t;

void test_constructor(void* obj, size_t size)
{
    (void)size;
    ((test_object_t*)obj)->value = 42;
    constructor_call_count++;
}

void test_destructor(void* obj, size_t size)
{
    (void)size;
    ((test_object_t*)obj)->value = 0;
    destructor_call_count++;
}

void slab_setUp(void)
{
    constructor_call_count = 0;
    destructor_call_count = 0;
}

void slab_tearDown(void)
{
}

// ============================================================================
// slab_count_total_chunks Tests
// ============================================================================

void test_CountTotalChunks_NoAlignment_CalculatesCorrectly(void)
{
    // Arrange
    size_t header = sizeof(slab_t);
    size_t available = PAGE_SIZE - header;
    unsigned int expected = available / (64 + sizeof(int));

    // Act
    unsigned int chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);

    // Assert
    TEST_ASSERT_EQUAL(expected, chunks);
}

void test_CountTotalChunks_WithAlignment_ReducesChunkCount(void)
{
    // Arrange & Act
    unsigned int chunks_no_align = slab_count_total_chunks(PAGE_SIZE, 32, 0);
    unsigned int chunks_with_align = slab_count_total_chunks(PAGE_SIZE, 32, 64);

    // Assert
    TEST_ASSERT_LESS_THAN(chunks_no_align, chunks_with_align);
}

void test_CountTotalChunks_LargeObject_FewChunks(void)
{
    // Arrange & Act
    unsigned int chunks = slab_count_total_chunks(PAGE_SIZE, 1024, 0);

    // Assert
    TEST_ASSERT_GREATER_THAN(0, chunks);
    TEST_ASSERT_LESS_THAN(10 * (PAGE_SIZE / 4096), chunks);
}

void test_CountTotalChunks_SmallObject_ManyChunks(void)
{
    // Arrange & Act
    unsigned int chunks = slab_count_total_chunks(PAGE_SIZE, 8, 0);

    // Assert
    TEST_ASSERT_GREATER_THAN(100, chunks);
}

void test_CountTotalChunks_AlignmentLargerThanObject_UsesAlignmentAsSize(void)
{
    // Arrange & Act
    unsigned int chunks_small = slab_count_total_chunks(PAGE_SIZE, 16, 64);
    unsigned int chunks_exact = slab_count_total_chunks(PAGE_SIZE, 64, 64);

    // Assert
    TEST_ASSERT_EQUAL(chunks_exact, chunks_small);
}

// ============================================================================
// slab_create / slab_destroy Tests
// ============================================================================

void test_SlabCreate_ReturnsNonNull(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);

    // Act
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Assert
    TEST_ASSERT_NOT_NULL(slab);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_SlabCreate_InitializesRefcountToZero(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);

    // Act
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Assert
    TEST_ASSERT_EQUAL(0, slab->refcnt);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_SlabCreate_InitializesFreeIndexToZero(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);

    // Act
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Assert
    TEST_ASSERT_EQUAL(0, slab->free_index);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_SlabCreate_InitializesLinksToNull(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);

    // Act
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Assert
    TEST_ASSERT_NULL(slab->next);
    TEST_ASSERT_NULL(slab->previous);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_SlabCreate_WithConstructor_CallsConstructor(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, sizeof(test_object_t), 0);

    // Act
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, sizeof(test_object_t), 0, test_constructor);

    // Assert
    TEST_ASSERT_EQUAL(total_chunks, constructor_call_count);

    slab_destroy(slab, PAGE_SIZE, total_chunks, sizeof(test_object_t), test_destructor);
}

void test_SlabDestroy_WithDestructor_CallsDestructor(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, sizeof(test_object_t), 0);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, sizeof(test_object_t), 0, test_constructor);
    destructor_call_count = 0;

    // Act
    slab_destroy(slab, PAGE_SIZE, total_chunks, sizeof(test_object_t), test_destructor);

    // Assert
    TEST_ASSERT_EQUAL(total_chunks, destructor_call_count);
}

// ============================================================================
// slab_construct Tests (bufctl initialization)
// ============================================================================

void test_SlabConstruct_BufctlFormsLinkedList(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);

    // Act
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Assert
    for (unsigned int i = 0; i < total_chunks - 1; i++)
        TEST_ASSERT_EQUAL(i + 1, slab->bufctl[i]);
    TEST_ASSERT_EQUAL(-1, slab->bufctl[total_chunks - 1]);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_SlabConstruct_FreeIndexStartsAtZero(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);

    // Act
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Assert
    TEST_ASSERT_EQUAL(0, slab->free_index);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

// ============================================================================
// get_slab_object_at_index Tests
// ============================================================================
void test_GetObjectAtIndex_Index0_ReturnsFirstObject(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);
    char* expected = (char*)slab + sizeof(slab_t) + (total_chunks * sizeof(int));

    // Act
    void* obj = get_slab_object_at_index(slab, 0);

    // Assert
    TEST_ASSERT_EQUAL_PTR(expected, obj);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_GetObjectAtIndex_Index1_ReturnsSecondObject(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Act
    void* obj0 = get_slab_object_at_index(slab, 0);
    void* obj1 = get_slab_object_at_index(slab, 1);

    // Assert
    TEST_ASSERT_EQUAL(64, (char*)obj1 - (char*)obj0);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_GetObjectAtIndex_WithAlignment_ReturnsAlignedAddress(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 32, 64);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 32, 64, NULL);

    // Act
    void* obj = get_slab_object_at_index(slab, 0);

    // Assert
    TEST_ASSERT_EQUAL(0, (uintptr_t)obj % 64);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 64, NULL);
}

void test_GetObjectAtIndex_WithAlignment_ObjectsSpacedByAlignedSize(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 32, 64);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 32, 64, NULL);

    // Act
    void* obj0 = get_slab_object_at_index(slab, 0);
    void* obj1 = get_slab_object_at_index(slab, 1);

    // Assert
    TEST_ASSERT_EQUAL(64, (char*)obj1 - (char*)obj0);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 64, NULL);
}

// ============================================================================
// get_slab_index_of_object Tests
// ============================================================================

void test_GetIndexOfObject_FirstObject_ReturnsZero(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);
    void* obj = get_slab_object_at_index(slab, 0);

    // Act
    int idx = get_slab_index_of_object(slab, obj);

    // Assert
    TEST_ASSERT_EQUAL(0, idx);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_GetIndexOfObject_FifthObject_ReturnsFour(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);
    void* obj = get_slab_object_at_index(slab, 4);

    // Act
    int idx = get_slab_index_of_object(slab, obj);

    // Assert
    TEST_ASSERT_EQUAL(4, idx);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void test_GetIndexOfObject_WithAlignment_ReturnsCorrectIndex(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 32, 64);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 32, 64, NULL);
    void* obj = get_slab_object_at_index(slab, 3);

    // Act
    int idx = get_slab_index_of_object(slab, obj);

    // Assert
    TEST_ASSERT_EQUAL(3, idx);

    slab_destroy(slab, PAGE_SIZE, total_chunks, 64, NULL);
}

void test_GetIndexOfObject_RoundTrip_AllObjects(void)
{
    // Arrange
    unsigned int total_chunks = slab_count_total_chunks(PAGE_SIZE, 64, 0);
    slab_t* slab = slab_create(PAGE_SIZE, total_chunks, 64, 0, NULL);

    // Act & Assert
    for (unsigned int i = 0; i < total_chunks; i++)
    {
        void* obj = get_slab_object_at_index(slab, i);
        int idx = get_slab_index_of_object(slab, obj);
        TEST_ASSERT_EQUAL(i, idx);
    }

    slab_destroy(slab, PAGE_SIZE, total_chunks, 0, NULL);
}

void run_slab_tests(void)
{
    RUN_TEST(test_CountTotalChunks_NoAlignment_CalculatesCorrectly);
    RUN_TEST(test_CountTotalChunks_WithAlignment_ReducesChunkCount);
    RUN_TEST(test_CountTotalChunks_LargeObject_FewChunks);
    RUN_TEST(test_CountTotalChunks_SmallObject_ManyChunks);
    RUN_TEST(test_CountTotalChunks_AlignmentLargerThanObject_UsesAlignmentAsSize);

    RUN_TEST(test_SlabCreate_ReturnsNonNull);
    RUN_TEST(test_SlabCreate_InitializesRefcountToZero);
    RUN_TEST(test_SlabCreate_InitializesFreeIndexToZero);
    RUN_TEST(test_SlabCreate_InitializesLinksToNull);
    RUN_TEST(test_SlabCreate_WithConstructor_CallsConstructor);
    RUN_TEST(test_SlabDestroy_WithDestructor_CallsDestructor);

    RUN_TEST(test_SlabConstruct_BufctlFormsLinkedList);
    RUN_TEST(test_SlabConstruct_FreeIndexStartsAtZero);

    RUN_TEST(test_GetObjectAtIndex_Index0_ReturnsFirstObject);
    RUN_TEST(test_GetObjectAtIndex_Index1_ReturnsSecondObject);
    RUN_TEST(test_GetObjectAtIndex_WithAlignment_ReturnsAlignedAddress);
    RUN_TEST(test_GetObjectAtIndex_WithAlignment_ObjectsSpacedByAlignedSize);

    RUN_TEST(test_GetIndexOfObject_FirstObject_ReturnsZero);
    RUN_TEST(test_GetIndexOfObject_FifthObject_ReturnsFour);
    RUN_TEST(test_GetIndexOfObject_WithAlignment_ReturnsCorrectIndex);
    RUN_TEST(test_GetIndexOfObject_RoundTrip_AllObjects);
}
