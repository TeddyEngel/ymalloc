#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "bench_rows_single.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "bench_rows_threads.h"
#include "bench_timing.h"

/* Rows 8 and 9 of the benchmark matrix in PLAN.md section 7. Both are single
 * threaded and report one CSV line per (pattern or size, allocator) pair. */

#define YM_BENCH_ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* Row 8 "realloc_growth": one growth sequence per call, repeated until
 * `operations` reallocate calls were done; ns/op = elapsed / realloc count.
 * A reallocate that returns NULL leaves the original block untouched, so the
 * sequence stops there and the old pointer is still freed. */
#define YM_BENCH_ROW_EIGHT_START_SIZE 16
#define YM_BENCH_ROW_EIGHT_STRING_MAXIMUM (1u * 1024u * 1024u)
#define YM_BENCH_ROW_EIGHT_VECTOR_MAXIMUM 65536

/* "realloc_string": grows one block from 16 bytes by 1.5x per step until the
 * next step would exceed 1 MiB, writing the new last byte each step. Returns
 * the reallocate count, 0 when the first realloc failed. */
static size_t ym_bench_realloc_string_sequence(const ym_bench_allocator_t* allocator)
{
	void* pointer = allocator->reallocate(NULL, YM_BENCH_ROW_EIGHT_START_SIZE);
	if (pointer == NULL)
		return 0;

	size_t realloc_count = 1;
	size_t size = YM_BENCH_ROW_EIGHT_START_SIZE;

	while (1)
	{
		size_t next_size = size + size / 2;
		if (next_size > YM_BENCH_ROW_EIGHT_STRING_MAXIMUM)
			break;

		void* next_pointer = allocator->reallocate(pointer, next_size);
		if (next_pointer == NULL)
			break;

		pointer = next_pointer;
		size = next_size;
		((volatile char*)pointer)[size - 1] = (char)realloc_count;
		realloc_count++;
	}

	allocator->release(pointer);
	return realloc_count;
}

/* "realloc_vector": grows one block by 16 bytes per step from 16 to 65536,
 * writing the new last byte each step. Returns the reallocate count, 0 when
 * the first realloc failed. */
static size_t ym_bench_realloc_vector_sequence(const ym_bench_allocator_t* allocator)
{
	void* pointer = allocator->reallocate(NULL, YM_BENCH_ROW_EIGHT_START_SIZE);
	if (pointer == NULL)
		return 0;

	size_t realloc_count = 1;
	for (size_t size = YM_BENCH_ROW_EIGHT_START_SIZE + 16;
		size <= YM_BENCH_ROW_EIGHT_VECTOR_MAXIMUM; size += 16)
	{
		void* next_pointer = allocator->reallocate(pointer, size);
		if (next_pointer == NULL)
			break;

		pointer = next_pointer;
		((volatile char*)pointer)[size - 1] = (char)(realloc_count & 0xFF);
		realloc_count++;
	}

	allocator->release(pointer);
	return realloc_count;
}

typedef size_t (*ym_bench_realloc_sequence_function)(const ym_bench_allocator_t*);

static void ym_bench_run_realloc_growth_pattern(const char* benchmark,
	ym_bench_realloc_sequence_function sequence,
	const ym_bench_threads_row_options_t* options,
	const ym_bench_allocator_t** allocators, size_t allocator_count)
{
	double* samples = calloc(allocator_count * options->repetitions, sizeof(double));
	if (samples == NULL)
		return;

	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = allocators[allocator_index];
		size_t reported_operations = options->operations;

		(void)sequence(allocator); /* one untimed warm-up sequence */

		for (size_t repetition_index = 0; repetition_index < options->repetitions;
			repetition_index++)
		{
			uint64_t start_time = ym_bench_now_nanoseconds();
			size_t realloc_count = 0;

			while (realloc_count < options->operations)
			{
				size_t sequence_count = sequence(allocator);
				if (sequence_count == 0)
					break;
				realloc_count += sequence_count;
			}

			uint64_t elapsed = ym_bench_now_nanoseconds() - start_time;
			reported_operations = realloc_count;
			if (realloc_count == 0)
				realloc_count = 1;

			samples[allocator_index * options->repetitions + repetition_index] =
				(double)elapsed / (double)realloc_count;
		}

		ym_bench_rows_print_line(8, benchmark, allocator->name, (size_t)0, 1,
			options->repetitions, reported_operations,
			&samples[allocator_index * options->repetitions]);
	}

	free(samples);
}

void ym_bench_run_realloc_growth_rows(const ym_bench_threads_row_options_t* options)
{
	const ym_bench_allocator_t* allocators[8];
	size_t allocator_count = ym_bench_rows_select_allocators(options,
		allocators, YM_BENCH_ARRAY_COUNT(allocators));
	if (allocator_count == 0)
		return;

	if (ym_bench_rows_selected(options, "realloc_string"))
		ym_bench_run_realloc_growth_pattern("realloc_string",
			ym_bench_realloc_string_sequence, options, allocators, allocator_count);

	if (ym_bench_rows_selected(options, "realloc_vector"))
		ym_bench_run_realloc_growth_pattern("realloc_vector",
			ym_bench_realloc_vector_sequence, options, allocators, allocator_count);
}

/* Row 9 "large": for each size, operations / 1000 iterations (at least 10)
 * of allocate, write the first and the last byte, free; ns/op per
 * allocate+free pair. */
#define YM_BENCH_ROW_NINE_ITERATION_DIVISOR 1000
#define YM_BENCH_ROW_NINE_MINIMUM_ITERATIONS 10

static const size_t row_nine_sizes[] =
{
	1u * 1024u * 1024u,
	4u * 1024u * 1024u,
	16u * 1024u * 1024u,
	64u * 1024u * 1024u,
	256u * 1024u * 1024u
};

void ym_bench_run_large_rows(const ym_bench_threads_row_options_t* options)
{
	if (!ym_bench_rows_selected(options, "large"))
		return;

	const ym_bench_allocator_t* allocators[8];
	size_t allocator_count = ym_bench_rows_select_allocators(options,
		allocators, YM_BENCH_ARRAY_COUNT(allocators));
	if (allocator_count == 0)
		return;

	size_t iterations = options->operations / YM_BENCH_ROW_NINE_ITERATION_DIVISOR;
	if (iterations < YM_BENCH_ROW_NINE_MINIMUM_ITERATIONS)
		iterations = YM_BENCH_ROW_NINE_MINIMUM_ITERATIONS;

	double* samples = calloc(allocator_count * options->repetitions, sizeof(double));
	if (samples == NULL)
		return;

	for (size_t size_index = 0; size_index < YM_BENCH_ARRAY_COUNT(row_nine_sizes);
		size_index++)
	{
		size_t size = row_nine_sizes[size_index];

		for (size_t allocator_index = 0; allocator_index < allocator_count;
			allocator_index++)
		{
			const ym_bench_allocator_t* allocator = allocators[allocator_index];

			void* warmup_pointer = allocator->allocate(size);
			if (warmup_pointer != NULL)
				allocator->release(warmup_pointer);

			for (size_t repetition_index = 0; repetition_index < options->repetitions;
				repetition_index++)
			{
				uint64_t start_time = ym_bench_now_nanoseconds();
				for (size_t iteration = 0; iteration < iterations; iteration++)
				{
					void* pointer = allocator->allocate(size);
					if (pointer == NULL)
						break;
					((volatile char*)pointer)[0] = (char)iteration;
					((volatile char*)pointer)[size - 1] = (char)iteration;
					allocator->release(pointer);
				}
				uint64_t elapsed = ym_bench_now_nanoseconds() - start_time;

				samples[allocator_index * options->repetitions + repetition_index] =
					(double)elapsed / (double)iterations;
			}

			ym_bench_rows_print_line(9, "large", allocator->name, size, 1,
				options->repetitions, iterations,
				&samples[allocator_index * options->repetitions]);
		}
	}

	free(samples);
}