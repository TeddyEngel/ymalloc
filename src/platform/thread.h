#ifndef YM_PLATFORM_THREAD_H
#define YM_PLATFORM_THREAD_H

#include <pthread.h>
#include <stdint.h>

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

/* The key and the direct-read flag. Both are written exactly once, during
 * the first ym_thread_slot_initialize() call, under pthread_once, before any
 * reader exists. Every later access only reads them. */
extern pthread_key_t ym_thread_slot_key;
extern int ym_thread_slot_direct;

/* Creates the key once and registers on_thread_exit as the thread-exit
 * destructor. Call from a single thread before any other use, or protect the
 * call with pthread_once; the key creation itself is pthread_once-protected.
 * Returns 0 on success. */
int ym_thread_slot_initialize(ym_thread_exit_function on_thread_exit);

/* Fast read of the calling thread's slot value, NULL if never set. */
YM_INLINE void* ym_thread_slot_get(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
	if (YM_LIKELY(ym_thread_slot_direct))
	{
		uintptr_t base;
		__asm__ volatile ("mrs %0, tpidrro_el0" : "=r"(base));
		base &= ~(uintptr_t)7;
		return ((void**)base)[ym_thread_slot_key];
	}
#endif
	return pthread_getspecific(ym_thread_slot_key);
}

/* Stores value in the calling thread's slot through pthread_setspecific. */
void ym_thread_slot_set(void* value);

/* 1 if the direct TSD read is in use, 0 if falling back to
 * pthread_getspecific. */
int ym_thread_slot_is_direct(void);

#endif