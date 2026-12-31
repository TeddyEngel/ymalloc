#ifndef YM_PLATFORM_LOCK_H
#define YM_PLATFORM_LOCK_H

/* A mutual-exclusion lock: os_unfair_lock on Apple, a pthread mutex
 * elsewhere. ThreadSanitizer understands both. */
#ifdef __APPLE__
#include <os/lock.h>
typedef struct ym_lock_s { os_unfair_lock lock; } ym_lock_t;
#define YM_LOCK_INITIALIZER { OS_UNFAIR_LOCK_INIT }
#else
#include <pthread.h>
typedef struct ym_lock_s { pthread_mutex_t mutex; } ym_lock_t;
#define YM_LOCK_INITIALIZER { PTHREAD_MUTEX_INITIALIZER }
#endif

/* Initializes a lock that was not created with YM_LOCK_INITIALIZER. */
void ym_lock_initialize(ym_lock_t* lock);

/* Blocks until the lock is free, then acquires it. */
void ym_lock_acquire(ym_lock_t* lock);

/* Releases a lock held by the calling thread. */
void ym_lock_release(ym_lock_t* lock);

/* Tries to acquire the lock without blocking. Returns 1 if the lock was
 * acquired, 0 otherwise. */
int ym_lock_try_acquire(ym_lock_t* lock);

#endif