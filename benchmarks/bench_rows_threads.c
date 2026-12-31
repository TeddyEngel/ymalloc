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

/* Rows 4 to 7 of the benchmark matrix in PLAN.md section 7. Row 4 runs
 * thread-local allocate/free mixes at growing thread counts; row 5 runs
 * producer/consumer pairs that hand objects across threads; row 6 is the
 * larson-style simulation; rows 7a and 7b probe false sharing. Every row
 * reports one CSV line per (thread count, allocator) pair built from
 * ym_bench_summarize. */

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

int ym_bench_rows_selected(const ym_bench_threads_row_options_t* options,
	const char* benchmark)
{
	if (options->filter == NULL)
		return 1;
	return strstr(benchmark, options->filter) != NULL;
}

/* Fills allocators with the selected allocators and returns how many. */
size_t ym_bench_rows_select_allocators(const ym_bench_threads_row_options_t* options,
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

void ym_bench_rows_print_line(int row, const char* benchmark,
	const char* allocator_name, size_t size, int thread_count,
	size_t repetitions, size_t operations, double* samples)
{
	ym_bench_summary_t summary;
	ym_bench_summarize(samples, repetitions, &summary);

	double operations_per_second = 1.0e9 / summary.median;
	long peak_rss_kilobytes = ym_bench_peak_rss_kilobytes();

	printf("%d,%s,%s,%zu,%d,%zu,%zu,%.2f,%.2f,%.2f,%.0f,%ld\n",
		row, benchmark, allocator_name, size, thread_count, repetitions,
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

		ym_bench_rows_print_line(4, "thread_scaling", allocator->name, (size_t)0,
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

		ym_bench_rows_print_line(5, "producer_consumer", allocator->name, (size_t)0,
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
/* Row 6 "larson": each thread owns 1000 slots pre-filled with random-size
 * objects. A repetition runs 10 rounds; in round r thread t works on the
 * slot array of thread (t + r) % T, so every array is touched by exactly one
 * thread per round and objects cross threads. Rounds are separated by
 * joining and restarting the threads. */
#define YM_BENCH_ROW_SIX_SLOTS 1000
#define YM_BENCH_ROW_SIX_ROUNDS 10
#define YM_BENCH_ROW_SIX_SIZE_MINIMUM 16
#define YM_BENCH_ROW_SIX_SIZE_MAXIMUM 1024
#define YM_BENCH_ROW_SIX_THREAD_COUNTS 3

static const size_t row_six_thread_counts[YM_BENCH_ROW_SIX_THREAD_COUNTS] =
	{ 4, 16, 30 };

typedef struct ym_bench_larson_state_s
{
	const ym_bench_allocator_t* allocator; /* read only after start */
	void** slots; /* target owner array; one thread per array per round */
	size_t iterations; /* read only after start */
	ym_bench_random_t random; /* owner thread only */
} ym_bench_larson_state_t;

static void* ym_bench_larson_thread_main(void* argument)
{
	ym_bench_larson_state_t* state = argument;

	for (size_t iteration = 0; iteration < state->iterations; iteration++)
	{
		size_t slot_index = ym_bench_random_range(&state->random, 0,
			YM_BENCH_ROW_SIX_SLOTS - 1);
		size_t size = ym_bench_random_range(&state->random,
			YM_BENCH_ROW_SIX_SIZE_MINIMUM, YM_BENCH_ROW_SIX_SIZE_MAXIMUM);

		state->allocator->release(state->slots[slot_index]);
		void* pointer = state->allocator->allocate(size);
		((volatile char*)pointer)[0] = (char)iteration;
		state->slots[slot_index] = pointer;
	}

	return NULL;
}

/* Fills every owner array untimed: each slot gets a random-size object with
 * its first byte written. */
static void ym_bench_larson_prefill(void** slots, size_t thread_count,
	const ym_bench_allocator_t* allocator)
{
	ym_bench_random_t random;
	ym_bench_random_seed(&random, (uint64_t)6000 + (uint64_t)thread_count);

	for (size_t owner = 0; owner < thread_count; owner++)
	{
		for (size_t slot = 0; slot < YM_BENCH_ROW_SIX_SLOTS; slot++)
		{
			size_t size = ym_bench_random_range(&random,
				YM_BENCH_ROW_SIX_SIZE_MINIMUM, YM_BENCH_ROW_SIX_SIZE_MAXIMUM);
			void* pointer = allocator->allocate(size);
			((volatile char*)pointer)[0] = (char)slot;
			slots[owner * YM_BENCH_ROW_SIX_SLOTS + slot] = pointer;
		}
	}
}

/* Runs round_count rounds and returns their summed elapsed nanoseconds. */
static uint64_t ym_bench_larson_run_rounds(ym_bench_larson_state_t* states,
	void** slots, size_t thread_count, size_t round_count,
	const ym_bench_allocator_t* allocator, size_t iterations_per_round,
	uint64_t seed_base)
{
	uint64_t total_elapsed = 0;

	for (size_t round = 0; round < round_count; round++)
	{
		for (size_t thread_index = 0; thread_index < thread_count; thread_index++)
		{
			ym_bench_larson_state_t* state = &states[thread_index];
			state->allocator = allocator;
			state->slots = slots + ((thread_index + round) % thread_count)
				* YM_BENCH_ROW_SIX_SLOTS;
			state->iterations = iterations_per_round;
			ym_bench_random_seed(&state->random,
				seed_base + (uint64_t)round * 100 + (uint64_t)thread_index);
		}

		total_elapsed += ym_bench_run_threads((unsigned)thread_count,
			ym_bench_larson_thread_main, states, sizeof(*states));
	}

	return total_elapsed;
}

/* Frees every live object untimed; runs after the last join. */
static void ym_bench_larson_free_all(void** slots, size_t thread_count,
	const ym_bench_allocator_t* allocator)
{
	for (size_t owner = 0; owner < thread_count; owner++)
	{
		for (size_t slot = 0; slot < YM_BENCH_ROW_SIX_SLOTS; slot++)
			allocator->release(slots[owner * YM_BENCH_ROW_SIX_SLOTS + slot]);
	}
}

static void ym_bench_run_larson_for_count(size_t thread_count,
	const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t allocator_count)
{
	void** slots = malloc(thread_count * YM_BENCH_ROW_SIX_SLOTS * sizeof(void*));
	ym_bench_larson_state_t* states = calloc(thread_count, sizeof(*states));
	double* samples = calloc(allocator_count * options->repetitions, sizeof(double));
	if (slots == NULL || states == NULL || samples == NULL)
	{
		free(slots);
		free(states);
		free(samples);
		return;
	}

	size_t iterations_per_round = options->operations / YM_BENCH_ROW_SIX_ROUNDS;
	if (iterations_per_round == 0)
		iterations_per_round = 1;

	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = allocators[allocator_index];

		ym_bench_larson_prefill(slots, thread_count, allocator);

		(void)ym_bench_larson_run_rounds(states, slots, thread_count,
			YM_BENCH_ROW_SIX_ROUNDS, allocator, iterations_per_round,
			(uint64_t)7000 + (uint64_t)thread_count);

		for (size_t repetition_index = 0; repetition_index < options->repetitions;
			repetition_index++)
		{
			uint64_t elapsed = ym_bench_larson_run_rounds(states, slots, thread_count,
				YM_BENCH_ROW_SIX_ROUNDS, allocator, iterations_per_round,
				(uint64_t)7000 + (uint64_t)thread_count * 10
					+ (uint64_t)repetition_index);

			samples[allocator_index * options->repetitions + repetition_index] =
				(double)elapsed / ((double)thread_count * (double)options->operations);
		}

		ym_bench_larson_free_all(slots, thread_count, allocator);

		ym_bench_rows_print_line(6, "larson", allocator->name, (size_t)0,
			(int)thread_count, options->repetitions, options->operations,
			&samples[allocator_index * options->repetitions]);
	}

	free(samples);
	free(states);
	free(slots);
}

void ym_bench_run_larson_rows(const ym_bench_threads_row_options_t* options)
{
	if (!ym_bench_rows_selected(options, "larson"))
		return;

	const ym_bench_allocator_t* allocators[8];
	size_t allocator_count = ym_bench_rows_select_allocators(options,
		allocators, YM_BENCH_ARRAY_COUNT(allocators));
	if (allocator_count == 0)
		return;

	for (size_t count_index = 0; count_index < YM_BENCH_ROW_SIX_THREAD_COUNTS;
		count_index++)
		ym_bench_run_larson_for_count(row_six_thread_counts[count_index],
			options, allocators, allocator_count);
}

/* Row 7a "cache_thrash": each thread allocates one 8-byte object and writes
 * it 1,000,000 times, repeated operations / 1000 times. Objects of different
 * threads land back to back, so false sharing shows up when they share a
 * cache line. ns/op is per object lifetime (allocate, 1,000,000 writes,
 * free) per thread. */
#define YM_BENCH_ROW_SEVEN_A_WRITE_COUNT 1000000
#define YM_BENCH_ROW_SEVEN_REPETITION_DIVISOR 1000
#define YM_BENCH_ROW_SEVEN_THREAD_COUNTS 3

static const size_t row_seven_thread_counts[YM_BENCH_ROW_SEVEN_THREAD_COUNTS] =
	{ 2, 8, 16 };

typedef struct ym_bench_thrash_state_s
{
	const ym_bench_allocator_t* allocator; /* read only after start */
	size_t outer_repeats; /* read only after start */
} ym_bench_thrash_state_t;

static void* ym_bench_thrash_thread_main(void* argument)
{
	ym_bench_thrash_state_t* state = argument;

	for (size_t repeat = 0; repeat < state->outer_repeats; repeat++)
	{
		void* object = state->allocator->allocate(8);
		volatile uint64_t* value = object;

		for (size_t write = 0; write < YM_BENCH_ROW_SEVEN_A_WRITE_COUNT; write++)
			*value = write;

		state->allocator->release(object);
	}

	return NULL;
}

static void ym_bench_run_cache_thrash_for_count(size_t thread_count,
	const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t allocator_count)
{
	ym_bench_thrash_state_t* states = calloc(thread_count, sizeof(*states));
	double* samples = calloc(allocator_count * options->repetitions, sizeof(double));
	if (states == NULL || samples == NULL)
	{
		free(states);
		free(samples);
		return;
	}

	size_t outer_repeats = options->operations / YM_BENCH_ROW_SEVEN_REPETITION_DIVISOR;
	if (outer_repeats == 0)
		outer_repeats = 1;

	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = allocators[allocator_index];

		for (size_t thread_index = 0; thread_index < thread_count; thread_index++)
		{
			states[thread_index].allocator = allocator;
			states[thread_index].outer_repeats = outer_repeats;
		}

		(void)ym_bench_run_threads((unsigned)thread_count,
			ym_bench_thrash_thread_main, states, sizeof(*states));

		for (size_t repetition_index = 0; repetition_index < options->repetitions;
			repetition_index++)
		{
			uint64_t elapsed = ym_bench_run_threads((unsigned)thread_count,
				ym_bench_thrash_thread_main, states, sizeof(*states));

			samples[allocator_index * options->repetitions + repetition_index] =
				(double)elapsed
					/ ((double)thread_count * (double)outer_repeats);
		}

		ym_bench_rows_print_line(7, "cache_thrash", allocator->name, (size_t)0,
			(int)thread_count, options->repetitions, options->operations,
			&samples[allocator_index * options->repetitions]);
	}

	free(samples);
	free(states);
}

void ym_bench_run_cache_thrash_rows(const ym_bench_threads_row_options_t* options)
{
	if (!ym_bench_rows_selected(options, "cache_thrash"))
		return;

	const ym_bench_allocator_t* allocators[8];
	size_t allocator_count = ym_bench_rows_select_allocators(options,
		allocators, YM_BENCH_ARRAY_COUNT(allocators));
	if (allocator_count == 0)
		return;

	for (size_t count_index = 0; count_index < YM_BENCH_ROW_SEVEN_THREAD_COUNTS;
		count_index++)
		ym_bench_run_cache_thrash_for_count(row_seven_thread_counts[count_index],
			options, allocators, allocator_count);
}

/* Row 7b "cache_scratch": main allocates T 8-byte objects back to back
 * (untimed) and hands object i to thread i; each thread frees it, then
 * repeats operations / 1000 times {allocate 8 bytes, write it 1000 times,
 * free}. ns/op is per such cycle per thread. */
#define YM_BENCH_ROW_SEVEN_B_WRITE_COUNT 1000

typedef struct ym_bench_scratch_state_s
{
	const ym_bench_allocator_t* allocator; /* read only after start */
	void* initial_object; /* owner thread only; NULL after the first run */
	size_t outer_repeats; /* read only after start */
} ym_bench_scratch_state_t;

static void* ym_bench_scratch_thread_main(void* argument)
{
	ym_bench_scratch_state_t* state = argument;

	if (state->initial_object != NULL)
	{
		state->allocator->release(state->initial_object);
		state->initial_object = NULL;
	}

	for (size_t repeat = 0; repeat < state->outer_repeats; repeat++)
	{
		void* object = state->allocator->allocate(8);
		volatile uint64_t* value = object;

		for (size_t write = 0; write < YM_BENCH_ROW_SEVEN_B_WRITE_COUNT; write++)
			*value = write;

		state->allocator->release(object);
	}

	return NULL;
}

static void ym_bench_run_cache_scratch_for_count(size_t thread_count,
	const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t allocator_count)
{
	ym_bench_scratch_state_t* states = calloc(thread_count, sizeof(*states));
	double* samples = calloc(allocator_count * options->repetitions, sizeof(double));
	if (states == NULL || samples == NULL)
	{
		free(states);
		free(samples);
		return;
	}

	size_t outer_repeats = options->operations / YM_BENCH_ROW_SEVEN_REPETITION_DIVISOR;
	if (outer_repeats == 0)
		outer_repeats = 1;

	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = allocators[allocator_index];

		for (size_t thread_index = 0; thread_index < thread_count; thread_index++)
		{
			states[thread_index].allocator = allocator;
			states[thread_index].outer_repeats = outer_repeats;
			/* Back-to-back allocations so neighbouring objects can share a
			 * cache line; untimed. */
			states[thread_index].initial_object = allocator->allocate(8);
		}

		(void)ym_bench_run_threads((unsigned)thread_count,
			ym_bench_scratch_thread_main, states, sizeof(*states));

		for (size_t repetition_index = 0; repetition_index < options->repetitions;
			repetition_index++)
		{
			uint64_t elapsed = ym_bench_run_threads((unsigned)thread_count,
				ym_bench_scratch_thread_main, states, sizeof(*states));

			samples[allocator_index * options->repetitions + repetition_index] =
				(double)elapsed
					/ ((double)thread_count * (double)outer_repeats);
		}

		ym_bench_rows_print_line(7, "cache_scratch", allocator->name, (size_t)0,
			(int)thread_count, options->repetitions, options->operations,
			&samples[allocator_index * options->repetitions]);
	}

	free(samples);
	free(states);
}

void ym_bench_run_cache_scratch_rows(const ym_bench_threads_row_options_t* options)
{
	if (!ym_bench_rows_selected(options, "cache_scratch"))
		return;

	const ym_bench_allocator_t* allocators[8];
	size_t allocator_count = ym_bench_rows_select_allocators(options,
		allocators, YM_BENCH_ARRAY_COUNT(allocators));
	if (allocator_count == 0)
		return;

	for (size_t count_index = 0; count_index < YM_BENCH_ROW_SEVEN_THREAD_COUNTS;
		count_index++)
		ym_bench_run_cache_scratch_for_count(row_seven_thread_counts[count_index],
			options, allocators, allocator_count);
}
