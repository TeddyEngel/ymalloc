#ifndef YM_PLATFORM_THREAD_H
#define YM_PLATFORM_THREAD_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include "platform/atomic.h"
#include "ym_common.h"

/* Per-thread slot for the heap pointer. Reads on the fast path must not
 * allocate and must not go through __thread on macOS: a __thread variable in
 * a dylib reaches __tlv_get_addr, which can call malloc on first access, and
 * inside a malloc replacement that is recursion. Instead a real key is
 * reserved with pthread_key_create (which also gives a thread-exit
 * destructor) and the thread's TSD array is read directly on Apple arm64.
 * Writes always go through pthread_setspecific so libpthread's destructor
 * bookkeeping stays correct. */

typedef void (*ym_thread_exit_function)(void* value);

/* Readiness modes of the slot. NOT_READY means the key has not been created
 * yet: ym_thread_slot_get returns NULL without touching any key, so a malloc
 * that runs before initialisation lands in the slow path instead of reading
 * a random TSD slot. DIRECT means the TSD array is read directly (Apple
 * arm64 only); PTHREAD means reads go through pthread_getspecific. */
#define YM_THREAD_SLOT_NOT_READY 0
#define YM_THREAD_SLOT_DIRECT    1
#define YM_THREAD_SLOT_PTHREAD   2

/* The key and the mode. The key is written exactly once, during the first
 * ym_thread_slot_initialize() call, under pthread_once. The mode starts at
 * NOT_READY and is written exactly once by that same pthread_once call,
 * after the key exists: DIRECT when the direct TSD read verified, otherwise
 * PTHREAD; it stays NOT_READY when key creation failed. A thread can also
 * read the mode BEFORE initialisation, so it is atomic: the initialising
 * thread publishes it with a release store, and a reader that then uses the
 * key (ym_thread_slot_get, ym_thread_slot_set) acquire-loads the mode, which
 * makes the key write visible. Readers that only use the mode as a flag
 * (ym_thread_slot_is_ready, ym_thread_slot_is_direct) load it relaxed. The
 * key itself needs no atomicity once the mode is acquire-loaded. */
extern pthread_key_t ym_thread_slot_key;
extern _Atomic int ym_thread_slot_mode;

/* Creates the key once and registers on_thread_exit as the thread-exit
 * destructor. Call from a single thread before any other use, or protect the
 * call with pthread_once; the key creation itself is pthread_once-protected.
 * Returns 0 on success. */
int ym_thread_slot_initialize(ym_thread_exit_function on_thread_exit);

/* Fast read of the calling thread's slot value, NULL if never set, and NULL
 * when the slot is not initialised yet (mode NOT_READY). */
YM_INLINE void* ym_thread_slot_get(void)
{
	/* acquire: pairs with the release store in ym_thread_slot_create_key,
	 * so the key is visible before it is read below. */
	int mode = ym_atomic_load_acquire(&ym_thread_slot_mode);
#if defined(__APPLE__) && defined(__aarch64__)
	if (YM_LIKELY(mode == YM_THREAD_SLOT_DIRECT))
	{
		uintptr_t base;
		__asm__ volatile ("mrs %0, tpidrro_el0" : "=r"(base));
		base &= ~(uintptr_t)7;
		return ((void**)base)[ym_thread_slot_key];
	}
#endif
	if (mode == YM_THREAD_SLOT_NOT_READY)
		return NULL;
	return pthread_getspecific(ym_thread_slot_key);
}

/* Stores value in the calling thread's slot through pthread_setspecific.
 * Does nothing when the slot is not initialised yet. */
void ym_thread_slot_set(void* value);

/* 1 if the slot is initialised and usable, 0 while it is NOT_READY. */
int ym_thread_slot_is_ready(void);

/* 1 if the direct TSD read is in use, 0 if falling back to
 * pthread_getspecific or not initialised yet. */
int ym_thread_slot_is_direct(void);

#endif