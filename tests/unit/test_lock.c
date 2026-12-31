#include "unity/unity.h"

#include "platform/atomic.h"
#include "platform/lock.h"

void test_LockAcquire_ThenRelease_CanAcquireAgain(void)
{
	// Arrange
	ym_lock_t lock;
	ym_lock_initialize(&lock);

	// Act
	ym_lock_acquire(&lock);
	ym_lock_release(&lock);
	int acquired_again = ym_lock_try_acquire(&lock);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, acquired_again);
	ym_lock_release(&lock);
}

void test_LockTryAcquire_WhenFree_ReturnsOne(void)
{
	// Arrange
	ym_lock_t lock;
	ym_lock_initialize(&lock);

	// Act
	int acquired = ym_lock_try_acquire(&lock);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, acquired);
	ym_lock_release(&lock);
}

void test_LockTryAcquire_WhenHeld_ReturnsZero(void)
{
	// Arrange
	ym_lock_t lock;
	ym_lock_initialize(&lock);
	ym_lock_acquire(&lock);

	// Act
	/* Both os_unfair_lock_trylock and pthread_mutex_trylock report failure
	 * when the lock is held, even by the calling thread. Never call
	 * ym_lock_acquire a second time here: os_unfair_lock would deadlock. */
	int second_acquire = ym_lock_try_acquire(&lock);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, second_acquire);
	ym_lock_release(&lock);
}

void test_LockInitializer_StaticLock_IsUsable(void)
{
	// Arrange
	static ym_lock_t static_lock = YM_LOCK_INITIALIZER;

	// Act
	int acquired = ym_lock_try_acquire(&static_lock);

	// Assert
	TEST_ASSERT_EQUAL_INT(1, acquired);
	ym_lock_release(&static_lock);
}

void test_AtomicCasWeakRelease_MatchingExpected_StoresDesired(void)
{
	// Arrange
	atomic_uint value = ATOMIC_VAR_INIT(7);
	unsigned int expected = 7;

	// Act
	/* The weak compare-exchange may fail spuriously, so retry until it
	 * succeeds. expected is refreshed on every failure. */
	int succeeded = 0;
	while (!succeeded)
		succeeded = ym_atomic_cas_weak_release(&value, &expected, 9);

	// Assert
	TEST_ASSERT_TRUE(succeeded);
	TEST_ASSERT_EQUAL_UINT(9, atomic_load(&value));
}

void test_AtomicCasStrongAcqRel_MismatchedExpected_UpdatesExpected(void)
{
	// Arrange
	atomic_uint value = ATOMIC_VAR_INIT(7);
	unsigned int expected = 123;

	// Act
	int succeeded = ym_atomic_cas_strong_acq_rel(&value, &expected, 9);

	// Assert
	TEST_ASSERT_FALSE(succeeded);
	TEST_ASSERT_EQUAL_UINT(7, expected);
	TEST_ASSERT_EQUAL_UINT(7, atomic_load(&value));
}

void test_AtomicExchangeAcquire_Always_ReturnsPreviousValue(void)
{
	// Arrange
	atomic_uint value = ATOMIC_VAR_INIT(1);

	// Act
	unsigned int first_previous = ym_atomic_exchange_acquire(&value, 2);
	unsigned int second_previous = ym_atomic_exchange_acquire(&value, 3);

	// Assert
	TEST_ASSERT_EQUAL_UINT(1, first_previous);
	TEST_ASSERT_EQUAL_UINT(2, second_previous);
	TEST_ASSERT_EQUAL_UINT(3, atomic_load(&value));
}

void run_lock_tests(void)
{
	RUN_TEST(test_LockAcquire_ThenRelease_CanAcquireAgain);
	RUN_TEST(test_LockTryAcquire_WhenFree_ReturnsOne);
	RUN_TEST(test_LockTryAcquire_WhenHeld_ReturnsZero);
	RUN_TEST(test_LockInitializer_StaticLock_IsUsable);
	RUN_TEST(test_AtomicCasWeakRelease_MatchingExpected_StoresDesired);
	RUN_TEST(test_AtomicCasStrongAcqRel_MismatchedExpected_UpdatesExpected);
	RUN_TEST(test_AtomicExchangeAcquire_Always_ReturnsPreviousValue);
}