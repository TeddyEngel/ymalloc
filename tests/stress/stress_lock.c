#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/lock.h"

#define STRESS_DEFAULT_ITERATIONS_PER_THREAD 200000
#define STRESS_DEFAULT_THREAD_COUNT 16
#define STRESS_MAX_THREADS 256
#define STRESS_FIELD_COUNT 8

/* Any thread may touch these, but only while holding stress_lock. */
static ym_lock_t stress_lock = YM_LOCK_INITIALIZER;
static uint64_t stress_shared_counter = 0;

/* Any thread may touch these, but only while holding stress_lock. */
typedef struct stress_shared_record_s
{
	uint64_t fields[STRESS_FIELD_COUNT];
} stress_shared_record_t;

static stress_shared_record_t stress_shared_record;

typedef struct stress_worker_arguments_s
{
	uint64_t iterations_per_thread;
	int use_try_acquire;
} stress_worker_arguments_t;

static void* stress_lock_worker(void* argument)
{
	const stress_worker_arguments_t* arguments = (const stress_worker_arguments_t*)argument;

	for (uint64_t iteration = 0; iteration < arguments->iterations_per_thread; iteration++)
	{
		if (arguments->use_try_acquire)
		{
			while (!ym_lock_try_acquire(&stress_lock))
				sched_yield();
		}
		else
			ym_lock_acquire(&stress_lock);

		stress_shared_counter++;
		for (size_t field_index = 0; field_index < STRESS_FIELD_COUNT; field_index++)
			stress_shared_record.fields[field_index]++;

		ym_lock_release(&stress_lock);
	}

	return NULL;
}

/* Resets the shared state, runs thread_count threads for iterations_per_thread
 * iterations each and verifies that every locked increment landed. Returns 1
 * on success. */
static int stress_run_phase(const stress_worker_arguments_t* arguments, uint64_t thread_count)
{
	stress_shared_counter = 0;
	memset(&stress_shared_record, 0, sizeof(stress_shared_record));

	pthread_t threads[STRESS_MAX_THREADS];
	for (uint64_t thread_index = 0; thread_index < thread_count; thread_index++)
	{
		if (pthread_create(&threads[thread_index], NULL, stress_lock_worker, (void*)arguments) != 0)
		{
			fprintf(stderr, "stress_lock: pthread_create failed for thread %" PRIu64 "\n", thread_index);
			return 0;
		}
	}

	for (uint64_t thread_index = 0; thread_index < thread_count; thread_index++)
		pthread_join(threads[thread_index], NULL);

	uint64_t expected_count = thread_count * arguments->iterations_per_thread;
	if (stress_shared_counter != expected_count)
	{
		fprintf(stderr, "stress_lock: counter mismatch: expected %" PRIu64 ", got %" PRIu64 "\n",
			expected_count, stress_shared_counter);
		return 0;
	}

	for (size_t field_index = 0; field_index < STRESS_FIELD_COUNT; field_index++)
	{
		if (stress_shared_record.fields[field_index] != expected_count)
		{
			fprintf(stderr, "stress_lock: field %zu mismatch: expected %" PRIu64 ", got %" PRIu64 "\n",
				field_index, expected_count, stress_shared_record.fields[field_index]);
			return 0;
		}
	}

	return 1;
}

int main(int argc, char** argv)
{
	uint64_t iterations_per_thread = STRESS_DEFAULT_ITERATIONS_PER_THREAD;
	if (argc > 1)
	{
		char* end_pointer = NULL;
		unsigned long long parsed_iterations = strtoull(argv[1], &end_pointer, 10);
		if (end_pointer == argv[1] || *end_pointer != '\0' || parsed_iterations == 0)
		{
			fprintf(stderr, "usage: %s [iterations_per_thread [thread_count]]\n", argv[0]);
			return 1;
		}
		iterations_per_thread = (uint64_t)parsed_iterations;
	}

	uint64_t thread_count = STRESS_DEFAULT_THREAD_COUNT;
	if (argc > 2)
	{
		char* end_pointer = NULL;
		unsigned long long parsed_threads = strtoull(argv[2], &end_pointer, 10);
		if (end_pointer == argv[2] || *end_pointer != '\0' || parsed_threads == 0 || parsed_threads > STRESS_MAX_THREADS)
		{
			fprintf(stderr, "usage: %s [iterations_per_thread [thread_count]]\n", argv[0]);
			return 1;
		}
		thread_count = (uint64_t)parsed_threads;
	}

	stress_worker_arguments_t arguments;
	arguments.iterations_per_thread = iterations_per_thread;
	arguments.use_try_acquire = 0;
	if (!stress_run_phase(&arguments, thread_count))
		return 1;

	arguments.use_try_acquire = 1;
	if (!stress_run_phase(&arguments, thread_count))
		return 1;

	printf("stress_lock: OK %" PRIu64 " increments\n", thread_count * iterations_per_thread);
	return 0;
}