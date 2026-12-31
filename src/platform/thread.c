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

/* The key is written once, during the first ym_thread_slot_initialize()
 * call, under ym_thread_slot_once. The mode starts at NOT_READY (zero
 * initialisation) and is written once by the same pthread_once call, after
 * the key exists, with a release store that publishes the key write. A
 * thread can also read the mode before initialisation, which is why it is
 * atomic. */
pthread_key_t ym_thread_slot_key;
_Atomic int ym_thread_slot_mode;

/* Installed by the first ym_thread_slot_initialize call with a strong CAS
 * from NULL (acq_rel) and read once by the once routine with an acquire
 * load, which pairs with that CAS. Atomic because ym_heap_bind can call
 * initialize concurrently from several threads. */
static _Atomic(ym_thread_exit_function) ym_thread_slot_exit_function;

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

/* Verifies direct mode only if a value just written through
 * pthread_setspecific is visible to the direct read. The slot is reset to
 * NULL afterwards: initialize runs before any thread sets a value. Returns
 * 1 when the direct read verified, 0 otherwise. */
static int ym_thread_slot_verify_direct_access(void)
{
	if (ym_thread_slot_key >= YM_THREAD_SLOT_DIRECT_KEY_LIMIT)
		return 0;

	static char sentinel_storage;
	void* sentinel_address = &sentinel_storage;

	pthread_setspecific(ym_thread_slot_key, sentinel_address);
	int verified = ym_thread_slot_read_direct() == sentinel_address;
	pthread_setspecific(ym_thread_slot_key, NULL);
	return verified;
}

#else

/* Direct TSD reads are Apple arm64 only; elsewhere the slot always falls
 * back to pthread_getspecific. A Linux __thread initial-exec path may come
 * later. */
static int ym_thread_slot_verify_direct_access(void)
{
	return 0;
}

#endif

static void ym_thread_slot_create_key(void)
{
	/* acquire: pairs with the strong CAS from NULL in
	 * ym_thread_slot_initialize that installed this function before the
	 * once routine could run. */
	ym_thread_exit_function exit_function =
		ym_atomic_load_acquire(&ym_thread_slot_exit_function);
	ym_thread_slot_create_result =
		pthread_key_create(&ym_thread_slot_key, exit_function);
	if (ym_thread_slot_create_result != 0)
		return;

	if (ym_thread_slot_verify_direct_access())
		/* release: publishes the key write; readers acquire-load the mode
		 * before they use the key. */
		ym_atomic_store_release(&ym_thread_slot_mode, YM_THREAD_SLOT_DIRECT);
	else
		/* release: pairs with the acquire loads in ym_thread_slot_get and
		 * ym_thread_slot_set. */
		ym_atomic_store_release(&ym_thread_slot_mode, YM_THREAD_SLOT_PTHREAD);
}

int ym_thread_slot_initialize(ym_thread_exit_function on_thread_exit)
{
	/* acquire: pairs with the release store in ym_thread_slot_create_key.
	 * Once the key exists every later call is a no-op and never touches the
	 * exit function again, which keeps concurrent ym_heap_bind callers off
	 * the installation path. */
	if (ym_atomic_load_acquire(&ym_thread_slot_mode) != YM_THREAD_SLOT_NOT_READY)
		return 0;

	/* Strong CAS from NULL with acq_rel: the first caller wins and keeps its
	 * function, losers fall back to the installed one. The acquire side
	 * pairs with the acquire load in ym_thread_slot_create_key. */
	ym_thread_exit_function expected = NULL;
	ym_atomic_cas_strong_acq_rel(&ym_thread_slot_exit_function, &expected, on_thread_exit);

	pthread_once(&ym_thread_slot_once, ym_thread_slot_create_key);

	return ym_thread_slot_create_result;
}

void ym_thread_slot_set(void* value)
{
	/* acquire: pairs with the release store in ym_thread_slot_create_key, so
	 * the key is visible before pthread_setspecific reads it. NOT_READY
	 * means the key does not exist yet, so the set is a no-op. */
	if (ym_atomic_load_acquire(&ym_thread_slot_mode) == YM_THREAD_SLOT_NOT_READY)
		return;
	pthread_setspecific(ym_thread_slot_key, value);
}

int ym_thread_slot_is_ready(void)
{
	/* relaxed: pairs with the release store in ym_thread_slot_create_key;
	 * the mode is only used as a flag here, the key is not touched. */
	return ym_atomic_load_relaxed(&ym_thread_slot_mode) != YM_THREAD_SLOT_NOT_READY;
}

int ym_thread_slot_is_direct(void)
{
	/* relaxed: pairs with the release store in ym_thread_slot_create_key;
	 * the mode is only used as a flag here, the key is not touched. */
	return ym_atomic_load_relaxed(&ym_thread_slot_mode) == YM_THREAD_SLOT_DIRECT;
}