#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

#include "platform/thread.h"

#define STRESS_THREAD_COUNT 32
#define STRESS_ROUND_COUNT 4
#define STRESS_READS_PER_THREAD 1000000

/* Any thread may touch these, but only while holding stress_exit_lock. */
static pthread_mutex_t stress_exit_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t stress_exit_callback_count;

static void stress_exit_callback(void* value)
{
	(void)value;
	pthread_mutex_lock(&stress_exit_lock);
	stress_exit_callback_count++;
	pthread_mutex_unlock(&stress_exit_lock);
}

typedef struct stress_worker_arguments_s
{
	void* slot_value;
} stress_worker_arguments_t;

/* Sets the slot to the worker's own value, then reads it back one million
 * times and returns the number of mismatched reads through the join result. */
static void* stress_thread_slot_worker(void* argument)
{
	const stress_worker_arguments_t* arguments = argument;
	void* expected_value = arguments->slot_value;
	uint64_t mismatch_count = 0;

	ym_thread_slot_set(expected_value);

	for (uint64_t read_index = 0; read_index < STRESS_READS_PER_THREAD; read_index++)
		if (ym_thread_slot_get() != expected_value)
			mismatch_count++;

	return (void*)(uintptr_t)mismatch_count;
}

int main(void)
{
	if (ym_thread_slot_initialize(stress_exit_callback) != 0)
	{
		fprintf(stderr, "stress_thread_slot: ym_thread_slot_initialize failed\n");
		return 1;
	}

	uint64_t expected_callback_count = 0;

	for (uint64_t round = 0; round < STRESS_ROUND_COUNT; round++)
	{
		pthread_t threads[STRESS_THREAD_COUNT];
		stress_worker_arguments_t arguments[STRESS_THREAD_COUNT];

		for (uint64_t thread_index = 0; thread_index < STRESS_THREAD_COUNT; thread_index++)
		{
			/* Heap-free unique value: the thread number plus one, never a
			 * pointer into any allocation. */
			uintptr_t slot_value = round * STRESS_THREAD_COUNT + thread_index + 1;
			arguments[thread_index].slot_value = (void*)slot_value;

			if (pthread_create(&threads[thread_index], NULL,
					stress_thread_slot_worker, &arguments[thread_index]) != 0)
			{
				fprintf(stderr, "stress_thread_slot: pthread_create failed for thread %" PRIu64 " of round %" PRIu64 "\n",
					thread_index, round);
				return 1;
			}
		}

		for (uint64_t thread_index = 0; thread_index < STRESS_THREAD_COUNT; thread_index++)
		{
			void* join_result = NULL;
			pthread_join(threads[thread_index], &join_result);

			uint64_t mismatch_count = (uint64_t)(uintptr_t)join_result;
			if (mismatch_count != 0)
			{
				fprintf(stderr, "stress_thread_slot: thread %" PRIu64 " of round %" PRIu64 " had %" PRIu64 " mismatched reads\n",
					thread_index, round, mismatch_count);
				return 1;
			}
		}

		expected_callback_count += STRESS_THREAD_COUNT;

		pthread_mutex_lock(&stress_exit_lock);
		uint64_t callback_count = stress_exit_callback_count;
		pthread_mutex_unlock(&stress_exit_lock);

		if (callback_count != expected_callback_count)
		{
			fprintf(stderr, "stress_thread_slot: exit callbacks after round %" PRIu64 ": expected %" PRIu64 ", got %" PRIu64 "\n",
				round, expected_callback_count, callback_count);
			return 1;
		}
	}

	printf("stress_thread_slot: OK\n");
	return 0;
}