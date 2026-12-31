#include "platform/lock.h"

#ifdef __APPLE__

void ym_lock_initialize(ym_lock_t* lock)
{
	lock->lock = OS_UNFAIR_LOCK_INIT;
}

void ym_lock_acquire(ym_lock_t* lock)
{
	os_unfair_lock_lock(&lock->lock);
}

void ym_lock_release(ym_lock_t* lock)
{
	os_unfair_lock_unlock(&lock->lock);
}

int ym_lock_try_acquire(ym_lock_t* lock)
{
	return os_unfair_lock_trylock(&lock->lock) ? 1 : 0;
}

#else

void ym_lock_initialize(ym_lock_t* lock)
{
	pthread_mutex_init(&lock->mutex, NULL);
}

void ym_lock_acquire(ym_lock_t* lock)
{
	pthread_mutex_lock(&lock->mutex);
}

void ym_lock_release(ym_lock_t* lock)
{
	pthread_mutex_unlock(&lock->mutex);
}

int ym_lock_try_acquire(ym_lock_t* lock)
{
	return pthread_mutex_trylock(&lock->mutex) == 0 ? 1 : 0;
}

#endif