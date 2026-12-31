#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>

#include "platform/thread.h"

/* The unit binary initializes the slot on its first test, so the NOT_READY
 * state cannot be observed there. This standalone binary checks the slot
 * before any initialization: get must return NULL without touching the key,
 * is_ready must report 0, and set must be a no-op. Only afterwards does it
 * initialize and verify that set/get work. */

static void stress_exit_callback(void* value)
{
	(void)value;
}

int main(void)
{
	if (ym_thread_slot_get() != NULL)
	{
		fprintf(stderr, "stress_thread_slot_not_ready: get before initialize did not return NULL\n");
		return 1;
	}

	if (ym_thread_slot_is_ready() != 0)
	{
		fprintf(stderr, "stress_thread_slot_not_ready: is_ready before initialize did not return 0\n");
		return 1;
	}

	ym_thread_slot_set((void*)(uintptr_t)1);
	if (ym_thread_slot_get() != NULL)
	{
		fprintf(stderr, "stress_thread_slot_not_ready: set before initialize was not a no-op\n");
		return 1;
	}

	if (ym_thread_slot_initialize(stress_exit_callback) != 0)
	{
		fprintf(stderr, "stress_thread_slot_not_ready: ym_thread_slot_initialize failed\n");
		return 1;
	}

	if (ym_thread_slot_is_ready() != 1)
	{
		fprintf(stderr, "stress_thread_slot_not_ready: is_ready after initialize did not return 1\n");
		return 1;
	}

	void* slot_value = (void*)(uintptr_t)42;
	ym_thread_slot_set(slot_value);
	if (ym_thread_slot_get() != slot_value)
	{
		fprintf(stderr, "stress_thread_slot_not_ready: set/get after initialize did not round-trip\n");
		return 1;
	}

	printf("stress_thread_slot_not_ready: OK\n");
	return 0;
}