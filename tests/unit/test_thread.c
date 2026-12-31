#include "unity/unity.h"

#include <pthread.h>

#include "platform/atomic.h"
#include "platform/thread.h"
#include "heap.h"

/* ym_thread_slot_initialize is once-only: the key, and with it the exit
 * callback, is created on the first call and shared by every test. The
 * library constructor (heap.c) wins that race, so the exit destructor is
 * heap_thread_exit: an exiting thread with a real heap in its slot hands
 * the heap to the pool (section 7). Tests therefore never leave a foreign
 * pointer in a thread that is about to exit. */
static pthread_mutex_t test_exit_lock = PTHREAD_MUTEX_INITIALIZER;
static void* test_exit_value;
static int test_exit_call_count;

static void test_thread_exit_callback(void* value)
{
	pthread_mutex_lock(&test_exit_lock);
	test_exit_value = value;
	test_exit_call_count++;
	pthread_mutex_unlock(&test_exit_lock);
}

typedef struct test_thread_result_s
{
	void* slot_value;
} test_thread_result_t;

static void* test_fresh_thread_read_slot(void* argument)
{
	test_thread_result_t* result = (test_thread_result_t*)argument;
	result->slot_value = ym_thread_slot_get();
	return NULL;
}

void test_SlotInitialize_CalledTwice_ReturnsZeroBothTimes(void)
{
	// Arrange
	/* Nothing to arrange: the key is created on the first call. */

	// Act
	int first_result = ym_thread_slot_initialize(test_thread_exit_callback);
	int second_result = ym_thread_slot_initialize(test_thread_exit_callback);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, first_result);
	TEST_ASSERT_EQUAL_INT(0, second_result);
}

void test_SlotGet_BeforeSet_ReturnsNull(void)
{
	// Arrange
	/* A fresh thread has never touched the slot. The check runs in a child
	 * thread because an earlier test may have set the main thread's slot. */
	TEST_ASSERT_EQUAL_INT(0, ym_thread_slot_initialize(test_thread_exit_callback));
	test_thread_result_t result;
	pthread_t thread;

	// Act
	pthread_create(&thread, NULL, test_fresh_thread_read_slot, &result);
	pthread_join(thread, NULL);

	// Assert
	TEST_ASSERT_NULL(result.slot_value);
}

void test_SlotSet_ThenGet_ReturnsValue(void)
{
	// Arrange
	static int value_storage;
	void* value = &value_storage;
	TEST_ASSERT_EQUAL_INT(0, ym_thread_slot_initialize(test_thread_exit_callback));

	// Act
	ym_thread_slot_set(value);
	void* read_back = ym_thread_slot_get();

	// Assert
	TEST_ASSERT_EQUAL_PTR(value, read_back);

	/* Leave the slot clean for the tests that follow. */
	ym_thread_slot_set(NULL);
}

typedef struct test_other_thread_arguments_s
{
	void* own_value;
	test_thread_result_t result;
} test_other_thread_arguments_t;

static void* test_other_thread_set_and_read(void* argument)
{
	test_other_thread_arguments_t* arguments = argument;
	ym_thread_slot_set(arguments->own_value);
	arguments->result.slot_value = ym_thread_slot_get();
	/* Clear the slot before exiting: the exit destructor treats the value
	 * as a heap, and this value is not one. */
	ym_thread_slot_set(NULL);
	return NULL;
}

void test_SlotGet_OtherThread_SeesItsOwnValue(void)
{
	// Arrange
	static int main_value_storage;
	static int child_value_storage;
	void* main_value = &main_value_storage;
	void* child_value = &child_value_storage;
	TEST_ASSERT_EQUAL_INT(0, ym_thread_slot_initialize(test_thread_exit_callback));

	ym_thread_slot_set(main_value);
	test_other_thread_arguments_t arguments;
	arguments.own_value = child_value;
	pthread_t thread;

	// Act
	pthread_create(&thread, NULL, test_other_thread_set_and_read, &arguments);
	pthread_join(thread, NULL);
	void* main_read_back = ym_thread_slot_get();

	// Assert
	TEST_ASSERT_EQUAL_PTR(child_value, arguments.result.slot_value);
	TEST_ASSERT_EQUAL_PTR(main_value, main_read_back);

	/* Leave the slot clean for the tests that follow. */
	ym_thread_slot_set(NULL);
}

void test_SlotIsDirect_OnAppleArm64_ReturnsOne(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
	// Arrange
	TEST_ASSERT_EQUAL_INT(0, ym_thread_slot_initialize(test_thread_exit_callback));

	// Act
	int direct = ym_thread_slot_is_direct();

	// Assert
	TEST_ASSERT_EQUAL_INT(1, direct);
	/* relaxed: the state word was published by the release store inside
	 * ym_thread_slot_initialize; this test only reads it as a flag. */
	TEST_ASSERT_EQUAL_INT(YM_THREAD_SLOT_DIRECT,
		(int)(ym_atomic_load_relaxed(&ym_thread_slot_state) & YM_THREAD_SLOT_MODE_MASK));
#else
	TEST_IGNORE_MESSAGE("direct TSD reads are only used on Apple arm64");
#endif
}

void test_SlotIsReady_AfterInitialize_ReturnsOne(void)
{
	// Arrange
	/* initialize is once-only, so an earlier test may already have run it;
	 * calling it again is harmless. */
	TEST_ASSERT_EQUAL_INT(0, ym_thread_slot_initialize(test_thread_exit_callback));

	// Act
	int ready = ym_thread_slot_is_ready();

	// Assert
	TEST_ASSERT_EQUAL_INT(1, ready);
}

void test_SlotState_AfterInitialize_HoldsKeyAndMode(void)
{
	// Arrange
	TEST_ASSERT_EQUAL_INT(0, ym_thread_slot_initialize(test_thread_exit_callback));

	// Act
	/* relaxed: published by the release store in ym_thread_slot_create_key;
	 * the test reads it once after initialize returned. */
	uintptr_t state = ym_atomic_load_relaxed(&ym_thread_slot_state);

	// Assert
	TEST_ASSERT_EQUAL_UINT64((uint64_t)ym_thread_slot_key, (uint64_t)(state >> YM_THREAD_SLOT_KEY_SHIFT));
	TEST_ASSERT_NOT_EQUAL(YM_THREAD_SLOT_NOT_READY, (int)(state & YM_THREAD_SLOT_MODE_MASK));
}

static void* test_thread_sets_slot_and_exits(void* argument)
{
	ym_thread_slot_set(argument);
	return NULL;
}

/* The exit destructor is the library's heap_thread_exit (section 7): a
 * thread exiting with a heap in its slot hands the heap to the pool, and
 * the next ym_heap_bind adopts it. */
void test_ThreadExit_WithHeap_SendsHeapToPool(void)
{
	// Arrange
	ym_heap_t* heap = ym_heap_create();
	TEST_ASSERT_NOT_NULL(heap);

	// Act: the thread exits while the slot holds the heap.
	pthread_t thread;
	pthread_create(&thread, NULL, test_thread_sets_slot_and_exits, heap);
	pthread_join(thread, NULL);

	// Assert: the exited thread's heap came back through the pool.
	ym_heap_t* adopted = ym_heap_bind();
	TEST_ASSERT_EQUAL_PTR(heap, adopted);

	ym_thread_slot_set(NULL);
	ym_heap_destroy_for_tests(heap);
}

void run_thread_tests(void)
{
	RUN_TEST(test_SlotInitialize_CalledTwice_ReturnsZeroBothTimes);
	RUN_TEST(test_SlotGet_BeforeSet_ReturnsNull);
	RUN_TEST(test_SlotSet_ThenGet_ReturnsValue);
	RUN_TEST(test_SlotGet_OtherThread_SeesItsOwnValue);
	RUN_TEST(test_SlotIsDirect_OnAppleArm64_ReturnsOne);
	RUN_TEST(test_SlotIsReady_AfterInitialize_ReturnsOne);
	RUN_TEST(test_SlotState_AfterInitialize_HoldsKeyAndMode);
	RUN_TEST(test_ThreadExit_WithHeap_SendsHeapToPool);
}