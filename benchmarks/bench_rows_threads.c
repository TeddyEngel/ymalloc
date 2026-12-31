#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "bench_rows_threads.h"

#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench_allocator.h"
#include "bench_random.h"
#include "bench_statistics.h"
#include "bench_threads.h"
#include "bench_timing.h"

/* Rows 4 and 5 of the benchmark matrix in PLAN.md section 7. Row 4 runs
 * thread-local allocate/free mixes at growing thread counts; row 5 runs
 * producer/consumer pairs that hand objects across threads. Both report one
 * CSV line per (thread count, allocator) pair built from ym_bench_summarize. */

#define YM_BENCH_ROW_FOUR_LIVE_SLOTS 64
#define YM_BENCH_ROW_FOUR_SIZE_MINIMUM 16
#define YM_BENCH_ROW_FOUR_SIZE_MAXIMUM 512
#define YM_BENCH_ROW_FOUR_THREAD_COUNTS 7
#define YM_BENCH_ROW_FIVE_SIZE_MINIMUM 16
#define YM_BENCH_ROW_FIVE_SIZE_MAXIMUM 1024
#define YM_BENCH_ROW_FIVE_RING_CAPACITY 1024
#define YM_BENCH_ROW_FIVE_PAIR_COUNTS 3

#define YM_BENCH_ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

static const size_t row_four_thread_counts[YM_BENCH_ROW_FOUR_THREAD_COUNTS] =
	{ 1, 2, 4, 8, 10, 16, 30 };

static const size_t row_five_pair_counts[YM_BENCH_ROW_FIVE_PAIR_COUNTS] = { 1, 4, 8 };

static int ym_bench_rows_selected(const ym_bench_threads_row_options_t* options,
	const char* benchmark)
{
	if (options->filter == NULL)
		return 1;
	return strstr(benchmark, options->filter) != NULL;
}

/* Fills allocators with the selected allocators and returns how many. */
static size_t ym_bench_rows_select_allocators(const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t maximum_count)
{
	const int select_all = strcmp(options->allocator_name, "all") == 0;
	size_t selected_count = 0;

	for (size_t allocator_index = 0; allocator_index < ym_bench_allocator_count();
		allocator_index++)
	{
		const ym_bench_allocator_t* allocator = ym_bench_allocator_at(allocator_index);
		if (!select_all && strcmp(allocator->name, options->allocator_name) != 0)
			continue;
		if (selected_count == maximum_count)
			break;
		allocators[selected_count++] = allocator;
	}

	return selected_count;
}

static void ym_bench_rows_print_line(int row, const char* benchmark,
	const char* allocator_name, int thread_count, size_t repetitions,
	size_t operations, double* samples)
{
	ym_bench_summary_t summary;
	ym_bench_summarize(samples, repetitions, &summary);

	double operations_per_second = 1.0e9 / summary.median;
	long peak_rss_kilobytes = ym_bench_peak_rss_kilobytes();

	printf("%d,%s,%s,%zu,%d,%zu,%zu,%.2f,%.2f,%.2f,%.0f,%ld\n",
		row, benchmark, allocator_name, (size_t)0, thread_count, repetitions,
		operations, summary.median, summary.percentile_95, summary.minimum,
		operations_per_second, peak_rss_kilobytes);
}

/* Row 4 state: everything one thread touches, owned by that thread only.
 * live_indices and free_indices track which of the 64 live_pointers slots
 * are in use, so allocate and free are both O(1). */
typedef struct ym_bench_scaling_state_s
{
	const ym_bench_allocator_t* allocator; /* read only after start */
	size_t operations; /* read only after start */
	ym_bench_random_t random; /* owner thread only */
	void* live_pointers[YM_BENCH_ROW_FOUR_LIVE_SLOTS];
	size_t live_indices[YM_BENCH_ROW_FOUR_LIVE_SLOTS];
	size_t free_indices[YM_BENCH_ROW_FOUR_LIVE_SLOTS];
	size_t live_count; /* owner thread only */
	size_t free_count; /* owner thread only */
} ym_bench_scaling_state_t;

static void ym_bench_scaling_initialize_state(ym_bench_scaling_state_t* state,
	const ym_bench_allocator_t* allocator, size_t thread_index,
	size_t thread_count, size_t operations)
{
	state->allocator = allocator;
	state->operations = operations;
	ym_bench_random_seed(&state->random,
		(uint64_t)4000 + (uint64_t)thread_count * 100 + (uint64_t)thread_index);

	for (size_t slot_index = 0; slot_index < YM_BENCH_ROW_FOUR_LIVE_SLOTS; slot_index++)
	{
		state->live_pointers[slot_index] = NULL;
		state->free_indices[slot_index] = slot_index;
	}
	state->live_count = 0;
	state->free_count = YM_BENCH_ROW_FOUR_LIVE_SLOTS;
}

static void* ym_bench_scaling_thread_main(void* argument)
{
	ym_bench_scaling_state_t* state = argument;
	ym_bench_random_t* random = &state->random;

	for (size_t operation_index = 0; operation_index < state->operations;
		operation_index++)
	{
		int allocate_coin = (int)(ym_bench_random_next(random) & 1);

		if (state->free_count > 0 && allocate_coin)
		{
			size_t size = ym_bench_random_range(random,
				YM_BENCH_ROW_FOUR_SIZE_MINIMUM, YM_BENCH_ROW_FOUR_SIZE_MAXIMUM);
			void* pointer = state->allocator->allocate(size);
			((volatile char*)pointer)[0] = (char)operation_index;

			size_t slot_index = state->free_indices[--state->free_count];
			state->live_pointers[slot_index] = pointer;
			state->live_indices[state->live_count++] = slot_index;
		}
		else if (state->live_count > 0)
		{
			size_t pick = ym_bench_random_range(random, 0, state->live_count - 1);
			size_t freed_index = state->live_indices[pick];
			void* pointer = state->live_pointers[freed_index];

			state->live_indices[pick] = state->live_indices[state->live_count - 1];
			state->live_count--;
			state->free_indices[state->free_count++] = freed_index;
			state->allocator->release(pointer);
		}
	}

	return NULL;
}

/* Frees whatever the timed run left live; runs after join, so the states
 * belong to the caller again. */
static void ym_bench_scaling_free_leftovers(ym_bench_scaling_state_t* states,
	size_t thread_count)
{
	for (size_t thread_index = 0; thread_index < thread_count; thread_index++)
	{
		ym_bench_scaling_state_t* state = &states[thread_index];
		for (size_t live_index = 0; live_index < state->live_count; live_index++)
			state->allocator->release(state->live_pointers[state->live_indices[live_index]]);
		state->live_count = 0;
		state->free_count = YM_BENCH_ROW_FOUR_LIVE_SLOTS;
	}
}

static void ym_bench_run_thread_scaling_for_count(size_t thread_count,
	const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t allocator_count)
{
	ym_bench_scaling_state_t* states = calloc(thread_count, sizeof(*states));
	if (states == NULL)
		return;
	double* samples = calloc(allocator_count * options->repetitions, sizeof(double));
	if (samples == NULL)
	{
		free(states);
		return;
	}

	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = allocators[allocator_index];

		for (size_t thread_index = 0; thread_index < thread_count; thread_index++)
			ym_bench_scaling_initialize_state(&states[thread_index], allocator,
				thread_index, thread_count, options->operations);
		(void)ym_bench_run_threads((unsigned)thread_count,
			ym_bench_scaling_thread_main, states, sizeof(*states));
		ym_bench_scaling_free_leftovers(states, thread_count);

		for (size_t repetition_index = 0; repetition_index < options->repetitions;
			repetition_index++)
		{
			for (size_t thread_index = 0; thread_index < thread_count; thread_index++)
				ym_bench_scaling_initialize_state(&states[thread_index], allocator,
					thread_index, thread_count, options->operations);

			uint64_t elapsed = ym_bench_run_threads((unsigned)thread_count,
				ym_bench_scaling_thread_main, states, sizeof(*states));
			ym_bench_scaling_free_leftovers(states, thread_count);

			samples[allocator_index * options->repetitions + repetition_index] =
				(double)elapsed / ((double)thread_count * (double)options->operations);
		}

		ym_bench_rows_print_line(4, "thread_scaling", allocator->name,
			(int)thread_count, options->repetitions, options->operations,
			&samples[allocator_index * options->repetitions]);
	}

	free(samples);
	free(states);
}

void ym_bench_run_thread_scaling_rows(const ym_bench_threads_row_options_t* options)
{
	if (!ym_bench_rows_selected(options, "thread_scaling"))
		return;

	const ym_bench_allocator_t* allocators[8];
	size_t allocator_count = ym_bench_rows_select_allocators(options,
		allocators, YM_BENCH_ARRAY_COUNT(allocators));
	if (allocator_count == 0)
		return;

	for (size_t count_index = 0; count_index < YM_BENCH_ROW_FOUR_THREAD_COUNTS;
		count_index++)
		ym_bench_run_thread_scaling_for_count(row_four_thread_counts[count_index],
			options, allocators, allocator_count);
}

/* Row 5 state: one per thread. Producers (indices 0 .. P - 1) allocate and
 * push into ring i; consumers (indices P .. 2P - 1) pop from ring i - P.
 * Everything is released inside the consumer, so nothing is left over. */
typedef struct ym_bench_pair_state_s
{
	int producer; /* read only after start */
	const ym_bench_allocator_t* allocator; /* read only after start */
	ym_bench_spsc_ring_t* ring; /* shared with the paired thread, used SPSC */
	size_t operations; /* read only after start */
	uint64_t seed; /* read only after start */
} ym_bench_pair_state_t;

static void* ym_bench_pair_thread_main(void* argument)
{
	ym_bench_pair_state_t* state = argument;

	if (state->producer)
	{
		ym_bench_random_t random;
		ym_bench_random_seed(&random, state->seed);

		for (size_t operation_index = 0; operation_index < state->operations;
			operation_index++)
		{
			size_t size = ym_bench_random_range(&random,
				YM_BENCH_ROW_FIVE_SIZE_MINIMUM, YM_BENCH_ROW_FIVE_SIZE_MAXIMUM);
			void* pointer = state->allocator->allocate(size);
			((volatile char*)pointer)[0] = (char)operation_index;

			while (ym_bench_spsc_ring_push(state->ring, pointer) == 0)
				sched_yield();
		}
		return NULL;
	}

	for (size_t operation_index = 0; operation_index < state->operations;
		operation_index++)
	{
		void* pointer = NULL;
		while ((pointer = ym_bench_spsc_ring_pop(state->ring)) == NULL)
			sched_yield();

		(void)((volatile char*)pointer)[0];
		state->allocator->release(pointer);
	}

	return NULL;
}

static void ym_bench_run_producer_consumer_for_pairs(size_t pair_count,
	const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t allocator_count)
{
	const size_t thread_count = 2 * pair_count;
	ym_bench_pair_state_t* states = calloc(thread_count, sizeof(*states));
	/* The ring holds _Alignas(128) atomics, so the buffer needs that
	 * alignment; aligned_alloc also requires a multiple-of-alignment size. */
	size_t rings_bytes = pair_count * sizeof(ym_bench_spsc_ring_t);
	rings_bytes = (rings_bytes + 127) & ~(size_t)127;
	ym_bench_spsc_ring_t* rings = aligned_alloc(128, rings_bytes);
	double* samples = calloc(allocator_count * options->repetitions, sizeof(double));
	if (states == NULL || rings == NULL || samples == NULL)
	{
		free(states);
		free(rings);
		free(samples);
		return;
	}

	for (size_t ring_index = 0; ring_index < pair_count; ring_index++)
	{
		if (ym_bench_spsc_ring_initialize(&rings[ring_index],
			YM_BENCH_ROW_FIVE_RING_CAPACITY) != 0)
		{
			free(states);
			free(rings);
			free(samples);
			return;
		}
	}

	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = allocators[allocator_index];

		for (size_t thread_index = 0; thread_index < thread_count; thread_index++)
		{
			ym_bench_pair_state_t* state = &states[thread_index];
			state->producer = (int)(thread_index < pair_count);
			state->allocator = allocator;
			state->ring = &rings[thread_index % pair_count];
			state->operations = options->operations;
			state->seed = (uint64_t)5000 + (uint64_t)pair_count * 10
				+ (uint64_t)(thread_index % pair_count);
		}

		/* One untimed warm-up repetition, then the timed ones, alternating
		 * nothing (one allocator per pass); samples stay per allocator. */
		(void)ym_bench_run_threads((unsigned)thread_count,
			ym_bench_pair_thread_main, states, sizeof(*states));

		for (size_t repetition_index = 0; repetition_index < options->repetitions;
			repetition_index++)
		{
			uint64_t elapsed = ym_bench_run_threads((unsigned)thread_count,
				ym_bench_pair_thread_main, states, sizeof(*states));

			samples[allocator_index * options->repetitions + repetition_index] =
				(double)elapsed / ((double)pair_count * (double)options->operations);
		}

		ym_bench_rows_print_line(5, "producer_consumer", allocator->name,
			(int)thread_count, options->repetitions, options->operations,
			&samples[allocator_index * options->repetitions]);
	}

	for (size_t ring_index = 0; ring_index < pair_count; ring_index++)
		ym_bench_spsc_ring_destroy(&rings[ring_index]);

	free(samples);
	free(rings);
	free(states);
}

void ym_bench_run_producer_consumer_rows(const ym_bench_threads_row_options_t* options)
{
	if (!ym_bench_rows_selected(options, "producer_consumer"))
		return;

	const ym_bench_allocator_t* allocators[8];
	size_t allocator_count = ym_bench_rows_select_allocators(options,
		allocators, YM_BENCH_ARRAY_COUNT(allocators));
	if (allocator_count == 0)
		return;

	for (size_t pair_index = 0; pair_index < YM_BENCH_ROW_FIVE_PAIR_COUNTS; pair_index++)
		ym_bench_run_producer_consumer_for_pairs(row_five_pair_counts[pair_index],
			options, allocators, allocator_count);
}