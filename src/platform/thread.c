#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "platform/thread.h"

#include <pthread.h>

/* Keys at or above this index are not read directly. On macOS 27.0.1 the
 * first key pthread_key_create hands out is 258 and creation fails at key
 * 768, so the TSD array holds 768 slots and every key the call can return
 * is a valid direct index below 768. The sentinel round-trip in
 * ym_thread_slot_verify_direct_access is the real gate; this limit only
 * excludes keys that could never be direct indices. A future OS that hands
 * out keys at or above this limit falls back to pthread_getspecific, which
 * is correct, just slower. */
#define YM_THREAD_SLOT_DIRECT_KEY_LIMIT 768

/* Written once, during the first ym_thread_slot_initialize() call, under
 * ym_thread_slot_once, before any reader exists. Every later access only
 * reads them. */
pthread_key_t ym_thread_slot_key;
int ym_thread_slot_direct;

/* Written by the single initializing thread before pthread_once, read once
 * by the once routine. */
static ym_thread_exit_function ym_thread_slot_exit_function;

/* Written by the once routine, read after pthread_once returns in every
 * thread; pthread_once provides the ordering. */
static int ym_thread_slot_create_result;

static pthread_once_t ym_thread_slot_once = PTHREAD_ONCE_INIT;

#if defined(__APPLE__) && defined(__aarch64__)

/* Reads the calling thread's TSD array directly: tpidrro_el0 holds the
 * per-thread control block, the low 3 bits are masked off, and the slot
 * value lives at [base + key * sizeof(void*)]. */
static void* ym_thread_slot_read_direct(void)
{
	uintptr_t base;
	__asm__ volatile ("mrs %0, tpidrro_el0" : "=r"(base));
	base &= ~(uintptr_t)7;
	return ((void**)base)[ym_thread_slot_key];
}

/* Enables direct mode only if a value just written through
 * pthread_setspecific is visible to the direct read. The slot is reset to
 * NULL afterwards: initialize runs before any thread sets a value. */
static void ym_thread_slot_verify_direct_access(void)
{
	if (ym_thread_slot_key >= YM_THREAD_SLOT_DIRECT_KEY_LIMIT)
		return;

	static char sentinel_storage;
	void* sentinel_address = &sentinel_storage;

	pthread_setspecific(ym_thread_slot_key, sentinel_address);
	if (ym_thread_slot_read_direct() == sentinel_address)
		ym_thread_slot_direct = 1;

	pthread_setspecific(ym_thread_slot_key, NULL);
}

#else

/* Direct TSD reads are Apple arm64 only; elsewhere the slot always falls
 * back to pthread_getspecific. A Linux __thread initial-exec path may come
 * later. */
static void ym_thread_slot_verify_direct_access(void)
{
}

#endif

static void ym_thread_slot_create_key(void)
{
	ym_thread_slot_create_result =
		pthread_key_create(&ym_thread_slot_key, ym_thread_slot_exit_function);
	if (ym_thread_slot_create_result != 0)
		return;

	ym_thread_slot_verify_direct_access();
}

int ym_thread_slot_initialize(ym_thread_exit_function on_thread_exit)
{
	/* The contract is that initialize runs from a single thread before any
	 * other use, so this write is safe; pthread_once serialises the key
	 * creation itself and later calls are no-ops. */
	ym_thread_slot_exit_function = on_thread_exit;

	pthread_once(&ym_thread_slot_once, ym_thread_slot_create_key);

	return ym_thread_slot_create_result;
}

void ym_thread_slot_set(void* value)
{
	pthread_setspecific(ym_thread_slot_key, value);
}

int ym_thread_slot_is_direct(void)
{
	return ym_thread_slot_direct;
}