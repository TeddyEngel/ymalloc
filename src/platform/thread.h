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
#define YM_THREAD_SLOT_MODE_MASK ((uintptr_t)3)
#define YM_THREAD_SLOT_KEY_SHIFT 2

/* The state word holds (key << YM_THREAD_SLOT_KEY_SHIFT) | mode. It starts at
 * 0 (NOT_READY, static zero init) and is written exactly once by the
 * pthread_once routine in ym_thread_slot_create_key with a release store,
 * after the key exists: DIRECT when the direct TSD read verified, otherwise
 * PTHREAD; it stays NOT_READY when key creation failed. A thread can also
 * read the state BEFORE initialisation, so it is atomic. ym_thread_slot_key
 * stays a plain variable for the cold paths (set, verify): they acquire-load
 * the state word first, which makes the key write visible. Readers that only
 * use the mode as a flag (ym_thread_slot_is_ready, ym_thread_slot_is_direct)
 * load the state word relaxed. */
extern pthread_key_t ym_thread_slot_key;
extern _Atomic(uintptr_t) ym_thread_slot_state;

/* Creates the key once and registers on_thread_exit as the thread-exit
 * destructor. Call from a single thread before any other use, or protect the
 * call with pthread_once; the key creation itself is pthread_once-protected.
 * Returns 0 on success. */
int ym_thread_slot_initialize(ym_thread_exit_function on_thread_exit);

/* Out-of-line pthread_getspecific read for PTHREAD mode; NULL for NOT_READY.
 * Kept out of ym_thread_slot_get so the fast path contains no call. */
void* ym_thread_slot_get_fallback(uintptr_t state);

/* Fast read of the calling thread's slot value, NULL if never set, and NULL
 * when the slot is not initialised yet (mode NOT_READY). */
YM_INLINE void* ym_thread_slot_get(void)
{
	/* relaxed: pairs with the release store in ym_thread_slot_create_key.
	 * The key travels in this same word, so the indexed load below depends
	 * on it by address; nothing else is published through the key, and the
	 * TSD slot itself is written only by this thread. */
	uintptr_t state = ym_atomic_load_relaxed(&ym_thread_slot_state);
#if defined(__APPLE__) && defined(__aarch64__)
	if (YM_LIKELY((state & YM_THREAD_SLOT_MODE_MASK) == YM_THREAD_SLOT_DIRECT))
	{
		uintptr_t base;
		__asm__ volatile ("mrs %0, tpidrro_el0" : "=r"(base));
		base &= ~(uintptr_t)7;
		return ((void**)base)[state >> YM_THREAD_SLOT_KEY_SHIFT];
	}
#endif
	return ym_thread_slot_get_fallback(state);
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