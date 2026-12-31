#include "bench_threads.h"

#include <pthread.h>
#include <stdlib.h>

#include "bench_timing.h"

int ym_bench_spsc_ring_initialize(ym_bench_spsc_ring_t* ring, size_t capacity)
{
	if (ring == NULL || capacity == 0 || (capacity & (capacity - 1)) != 0)
		return -1;

	ring->slots = malloc(capacity * sizeof(void*));
	if (ring->slots == NULL)
		return -1;

	atomic_store_explicit(&ring->head, 0, memory_order_relaxed);
	atomic_store_explicit(&ring->tail, 0, memory_order_relaxed);
	ring->capacity = capacity;
	return 0;
}

void ym_bench_spsc_ring_destroy(ym_bench_spsc_ring_t* ring)
{
	free(ring->slots);
	ring->slots = NULL;
}

int ym_bench_spsc_ring_push(ym_bench_spsc_ring_t* ring, void* pointer)
{
	size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
	size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
	/* acquire load of head: pairs with the release store of head in pop() */

	if (tail - head == ring->capacity)
		return 0;

	ring->slots[tail & (ring->capacity - 1)] = pointer;
	atomic_store_explicit(&ring->tail, tail + 1, memory_order_release);
	/* release store of tail: pairs with the acquire load of tail in pop() */

	return 1;
}

void* ym_bench_spsc_ring_pop(ym_bench_spsc_ring_t* ring)
{
	size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
	size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
	/* acquire load of tail: pairs with the release store of tail in push() */

	if (head == tail)
		return NULL;

	void* pointer = ring->slots[head & (ring->capacity - 1)];
	atomic_store_explicit(&ring->head, head + 1, memory_order_release);
	/* release store of head: pairs with the acquire load of head in push() */

	return pointer;
}

/* Shared state for one ym_bench_run_threads call. The ready counter and the
 * start timestamp are touched by every thread atomically; the elapsed array
 * is written by each thread in its own slot and read by main after join. */
typedef struct ym_bench_thread_gate_s
{
	_Alignas(128) _Atomic size_t ready_count;
	char padding_ready_count[120];
	_Alignas(128) _Atomic uint64_t start_timestamp;
	char padding_start_timestamp[120];
	size_t thread_count;
	void* (*thread_main)(void*);
	void* arguments;
	size_t argument_size;
	uint64_t* elapsed_per_thread; /* thread i writes its own slot only */
} ym_bench_thread_gate_t;

/* One pthread argument: the shared gate plus this thread's slice of the
 * user argument block. */
typedef struct ym_bench_thread_unit_s
{
	ym_bench_thread_gate_t* gate;
	size_t thread_index;
	void* user_arguments;
} ym_bench_thread_unit_t;

static void* ym_bench_thread_entry(void* argument)
{
	ym_bench_thread_unit_t* unit = argument;
	ym_bench_thread_gate_t* gate = unit->gate;

	size_t arrived = atomic_fetch_add_explicit(&gate->ready_count, 1,
		memory_order_acq_rel) + 1;

	if (arrived == gate->thread_count)
		atomic_store_explicit(&gate->start_timestamp, ym_bench_now_nanoseconds(),
			memory_order_release);
	/* release store of start_timestamp: pairs with the acquire loads that
	 * spin on it in every thread, including this one */

	while (atomic_load_explicit(&gate->start_timestamp, memory_order_acquire) == 0)
		;

	uint64_t start_time = ym_bench_now_nanoseconds();
	gate->thread_main(unit->user_arguments);
	uint64_t elapsed = ym_bench_now_nanoseconds() - start_time;

	gate->elapsed_per_thread[unit->thread_index] = elapsed;
	return NULL;
}

uint64_t ym_bench_run_threads(unsigned thread_count, void* (*thread_main)(void*),
	void* arguments, size_t argument_size)
{
	if (thread_count == 0 || thread_main == NULL)
		return 0;

	ym_bench_thread_gate_t gate = { 0 };
	gate.thread_count = thread_count;
	gate.thread_main = thread_main;
	gate.arguments = arguments;
	gate.argument_size = argument_size;

	uint64_t* elapsed_per_thread = calloc(thread_count, sizeof(uint64_t));
	if (elapsed_per_thread == NULL)
		return 0;
	gate.elapsed_per_thread = elapsed_per_thread;

	pthread_t* thread_identifiers = malloc(thread_count * sizeof(pthread_t));
	ym_bench_thread_unit_t* units = malloc(thread_count * sizeof(ym_bench_thread_unit_t));
	if (thread_identifiers == NULL || units == NULL)
	{
		free(elapsed_per_thread);
		free(thread_identifiers);
		free(units);
		return 0;
	}

	unsigned started_count = 0;
	for (unsigned thread_index = 0; thread_index < thread_count; thread_index++)
	{
		units[thread_index].gate = &gate;
		units[thread_index].thread_index = thread_index;
		units[thread_index].user_arguments = (char*)arguments + thread_index * argument_size;

		if (pthread_create(&thread_identifiers[thread_index], NULL,
			ym_bench_thread_entry, &units[thread_index]) != 0)
		{
			/* Join whatever already started, then give up. */
			for (unsigned join_index = 0; join_index < started_count; join_index++)
				pthread_join(thread_identifiers[join_index], NULL);
			free(elapsed_per_thread);
			free(thread_identifiers);
			free(units);
			return 0;
		}
		started_count++;
	}

	uint64_t maximum_elapsed = 0;
	for (unsigned thread_index = 0; thread_index < thread_count; thread_index++)
	{
		pthread_join(thread_identifiers[thread_index], NULL);
		if (elapsed_per_thread[thread_index] > maximum_elapsed)
			maximum_elapsed = elapsed_per_thread[thread_index];
	}

	free(elapsed_per_thread);
	free(thread_identifiers);
	free(units);
	return maximum_elapsed;
}