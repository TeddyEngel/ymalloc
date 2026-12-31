#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "platform/thread.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Regression test for the ym_thread_slot_initialize race: 32 threads call it
   simultaneously with the same exit function. The test only references
   platform/thread.h symbols, so heap.o is never pulled in from the static
   library and its start-up constructor does not run: the slot really starts
   NOT_READY and the threads race on first initialisation. */

#define THREAD_COUNT 32

static _Atomic int g_start;
static _Atomic int g_exit_calls;
static int g_thread_count = THREAD_COUNT;

static void test_thread_exit(void* value)
{
	if (value == NULL)
	{
		fprintf(stderr, "stress_thread_slot_initialize_race: exit callback got NULL value\n");
		atomic_store(&g_exit_calls, -1);
		return;
	}
	ym_atomic_fetch_add_acq_rel(&g_exit_calls, 1);
}

typedef struct ThreadArgument
{
	uint32_t index;
	int error;
} ThreadArgument;

static void* threadMain(void* argument)
{
	ThreadArgument* threadArgument = (ThreadArgument*)argument;

	while (ym_atomic_load_acquire(&g_start) == 0)
		;

	if (ym_thread_slot_initialize(test_thread_exit) != 0)
	{
		fprintf(stderr, "stress_thread_slot_initialize_race: initialize failed on thread %u\n",
				threadArgument->index);
		threadArgument->error = 1;
		return NULL;
	}

	void* value = (void*)(uintptr_t)(threadArgument->index + 1);
	ym_thread_slot_set(value);
	if (ym_thread_slot_get() != value)
	{
		fprintf(stderr, "stress_thread_slot_initialize_race: slot readback mismatch on thread %u\n",
				threadArgument->index);
		threadArgument->error = 1;
		return NULL;
	}
	if (!ym_thread_slot_is_ready())
	{
		fprintf(stderr, "stress_thread_slot_initialize_race: slot not ready on thread %u\n",
				threadArgument->index);
		threadArgument->error = 1;
		return NULL;
	}
	return NULL;
}

int main(int argc, char** argv)
{
	if (argc > 1)
	{
		char* end = NULL;
		long scale = strtol(argv[1], &end, 10);
		if (end == NULL || *end != '\0' || scale < 1)
		{
			fprintf(stderr, "usage: %s [scale]\n", argv[0]);
			return 1;
		}
		g_thread_count = THREAD_COUNT * (int)scale;
	}

	ThreadArgument* arguments = calloc((size_t)g_thread_count, sizeof(*arguments));
	pthread_t* threads = calloc((size_t)g_thread_count, sizeof(*threads));
	if (arguments == NULL || threads == NULL)
	{
		fprintf(stderr, "stress_thread_slot_initialize_race: out of memory\n");
		return 1;
	}

	atomic_store(&g_start, 0);
	atomic_store(&g_exit_calls, 0);

	for (int i = 0; i < g_thread_count; i++)
	{
		arguments[i].index = (uint32_t)i;
		arguments[i].error = 0;
		if (pthread_create(&threads[i], NULL, threadMain, &arguments[i]) != 0)
		{
			fprintf(stderr, "stress_thread_slot_initialize_race: pthread_create failed\n");
			return 1;
		}
	}

	/* release store: every thread acquire-loads this flag before the first
	 * ym_thread_slot_initialize call. */
	ym_atomic_store_release(&g_start, 1);

	for (int i = 0; i < g_thread_count; i++)
	{
		pthread_join(threads[i], NULL);
		if (arguments[i].error != 0)
			return 1;
	}

	int exitCalls = ym_atomic_load_acquire(&g_exit_calls);
	if (exitCalls != g_thread_count)
	{
		fprintf(stderr, "stress_thread_slot_initialize_race: exit callback ran %d times, expected %d\n",
				exitCalls, g_thread_count);
		return 1;
	}

	printf("stress_thread_slot_initialize_race: OK\n");
	free(arguments);
	free(threads);
	return 0;
}