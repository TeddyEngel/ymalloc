#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bench_allocator.h"
#include "bench_random.h"
#include "bench_statistics.h"
#include "bench_timing.h"
#include "slab_cache.h"

/* Rows 1 to 3 of the benchmark matrix in PLAN.md section 7. Rows 4 to 12
 * come with later sessions. */

#define YM_BENCH_THREADS 1
#define YM_BENCH_RANDOM_SIZE_MINIMUM 8
#define YM_BENCH_RANDOM_SIZE_MAXIMUM 1024
#define YM_BENCH_RANDOM_SIZES_SEED 42
#define YM_BENCH_SHUFFLE_ORDER_SEED 43
#define YM_BENCH_SLAB_CACHE_ALIGN 8

static const size_t row_one_sizes[] =
{
	8, 16, 32, 48, 64, 96, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768
};

static const size_t row_two_sizes[] = { 16, 32, 64, 128, 256, 512, 1024 };

#define YM_BENCH_ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* Stops the compiler from eliding allocations: every allocated pointer is
 * touched and folded into this sink. */
volatile uintptr_t ym_bench_sink = 0;

typedef struct ym_bench_options_s
{
	const char* allocator_name; /* "all" or one registered name */
	size_t repetitions;
	size_t operations;
	const char* filter; /* NULL when not given */
} ym_bench_options_t;

typedef struct ym_bench_run_context_s
{
	const ym_bench_allocator_t* allocator;
	void** pointers; /* sized to operations, owned by the caller */
	size_t size; /* 0 for row 3, sizes come from random_sizes */
	size_t operations;
	const size_t* random_sizes; /* row 3 only */
	const size_t* shuffled_indices; /* row 3 only */
	slab_cache_t* slab_cache; /* row 2 slab_cache column only */
} ym_bench_run_context_t;

typedef double (*ym_bench_repetition_function)(void* run_context);

static void ym_bench_touch_pointer(void* pointer, size_t index)
{
	((volatile char*)pointer)[0] = (char)index;
	ym_bench_sink ^= (uintptr_t)pointer;
}

static void* ym_bench_context_allocate(const ym_bench_run_context_t* context)
{
	if (context->slab_cache != NULL)
		return slab_cache_alloc(context->slab_cache);
	return context->allocator->allocate(context->size);
}

static void ym_bench_context_release(const ym_bench_run_context_t* context, void* pointer)
{
	if (context->slab_cache != NULL)
	{
		slab_cache_free(context->slab_cache, pointer);
		return;
	}
	context->allocator->release(pointer);
}

/* Row 1 "alloc": time operations allocations of size, free untimed after. */
static double ym_bench_allocate_repetition(void* run_context)
{
	ym_bench_run_context_t* context = run_context;

	uint64_t start_time = ym_bench_now_nanoseconds();
	for (size_t i = 0; i < context->operations; i++)
	{
		void* pointer = context->allocator->allocate(context->size);
		ym_bench_touch_pointer(pointer, i);
		context->pointers[i] = pointer;
	}
	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_time;

	for (size_t i = 0; i < context->operations; i++)
		context->allocator->release(context->pointers[i]);

	return (double)elapsed_nanoseconds / (double)context->operations;
}

/* Row 1 "free": allocate untimed, time freeing in allocation order. */
static double ym_bench_free_repetition(void* run_context)
{
	ym_bench_run_context_t* context = run_context;

	for (size_t i = 0; i < context->operations; i++)
	{
		void* pointer = context->allocator->allocate(context->size);
		ym_bench_touch_pointer(pointer, i);
		context->pointers[i] = pointer;
	}

	uint64_t start_time = ym_bench_now_nanoseconds();
	for (size_t i = 0; i < context->operations; i++)
		context->allocator->release(context->pointers[i]);
	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_time;

	return (double)elapsed_nanoseconds / (double)context->operations;
}

/* Row 1 "alloc_free_cycle": time operations iterations of
 * {allocate; touch; release}. */
static double ym_bench_alloc_free_cycle_repetition(void* run_context)
{
	ym_bench_run_context_t* context = run_context;

	uint64_t start_time = ym_bench_now_nanoseconds();
	for (size_t i = 0; i < context->operations; i++)
	{
		void* pointer = context->allocator->allocate(context->size);
		ym_bench_touch_pointer(pointer, i);
		context->allocator->release(pointer);
	}
	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_time;

	return (double)elapsed_nanoseconds / (double)context->operations;
}

/* Row 2 "fixed_alloc_free": time operations allocations then operations
 * frees; ns per op = total / (2 * operations). */
static double ym_bench_fixed_alloc_free_repetition(void* run_context)
{
	ym_bench_run_context_t* context = run_context;

	uint64_t start_time = ym_bench_now_nanoseconds();
	for (size_t i = 0; i < context->operations; i++)
	{
		void* pointer = ym_bench_context_allocate(context);
		ym_bench_touch_pointer(pointer, i);
		context->pointers[i] = pointer;
	}
	for (size_t i = 0; i < context->operations; i++)
		ym_bench_context_release(context, context->pointers[i]);
	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_time;

	return (double)elapsed_nanoseconds / (double)(2 * context->operations);
}

/* Row 3 "random_lifo": allocate all in random sizes, free in reverse
 * order; ns per op = total / (2 * operations). */
static double ym_bench_random_lifo_repetition(void* run_context)
{
	ym_bench_run_context_t* context = run_context;

	uint64_t start_time = ym_bench_now_nanoseconds();
	for (size_t i = 0; i < context->operations; i++)
	{
		void* pointer = context->allocator->allocate(context->random_sizes[i]);
		ym_bench_touch_pointer(pointer, i);
		context->pointers[i] = pointer;
	}
	for (size_t i = context->operations; i > 0; i--)
		context->allocator->release(context->pointers[i - 1]);
	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_time;

	return (double)elapsed_nanoseconds / (double)(2 * context->operations);
}

/* Row 3 "random_shuffled": allocate all, free in shuffled order; ns per op
 * = total / (2 * operations). */
static double ym_bench_random_shuffled_repetition(void* run_context)
{
	ym_bench_run_context_t* context = run_context;

	uint64_t start_time = ym_bench_now_nanoseconds();
	for (size_t i = 0; i < context->operations; i++)
	{
		void* pointer = context->allocator->allocate(context->random_sizes[i]);
		ym_bench_touch_pointer(pointer, i);
		context->pointers[i] = pointer;
	}
	for (size_t i = 0; i < context->operations; i++)
		context->allocator->release(context->pointers[context->shuffled_indices[i]]);
	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_time;

	return (double)elapsed_nanoseconds / (double)(2 * context->operations);
}

static void ym_bench_fail(const char* message)
{
	fprintf(stderr, "ym_bench: %s\n", message);
	exit(1);
}

static void** ym_bench_allocate_pointer_array(size_t operations)
{
	void** pointers = malloc(operations * sizeof(void*));
	if (pointers == NULL)
		ym_bench_fail("out of memory for the pointer array");
	return pointers;
}

static int ym_bench_benchmark_selected(const ym_bench_options_t* options, const char* benchmark)
{
	if (options->filter == NULL)
		return 1;
	return strstr(benchmark, options->filter) != NULL;
}

/* One untimed warm-up repetition, then the timed repetitions, then one CSV
 * line built from ym_bench_summarize. */
static void ym_bench_run_and_report(int row, const char* benchmark, const char* allocator_name,
	size_t size, const ym_bench_run_context_t* context,
	ym_bench_repetition_function repetition, size_t repetitions, size_t operations)
{
	double* samples = malloc(repetitions * sizeof(double));
	if (samples == NULL)
		ym_bench_fail("out of memory for the samples");

	(void)repetition((void*)context);

	for (size_t i = 0; i < repetitions; i++)
		samples[i] = repetition((void*)context);

	ym_bench_summary_t summary;
	ym_bench_summarize(samples, repetitions, &summary);

	double operations_per_second = 1.0e9 / summary.median;
	long peak_rss_kilobytes = ym_bench_peak_rss_kilobytes();

	printf("%d,%s,%s,%zu,%d,%zu,%zu,%.2f,%.2f,%.2f,%.0f,%ld\n",
		row, benchmark, allocator_name, size, YM_BENCH_THREADS,
		repetitions, operations, summary.median, summary.percentile_95,
		summary.minimum, operations_per_second, peak_rss_kilobytes);

	free(samples);
}

static void ym_bench_parse_arguments(int argument_count, char** arguments, ym_bench_options_t* options)
{
	for (int argument_index = 1; argument_index < argument_count; argument_index++)
	{
		const char* argument = arguments[argument_index];
		if (strncmp(argument, "--allocator=", 12) == 0)
			options->allocator_name = argument + 12;
		else if (strncmp(argument, "--repetitions=", 14) == 0)
			options->repetitions = (size_t)strtoul(argument + 14, NULL, 10);
		else if (strncmp(argument, "--operations=", 13) == 0)
			options->operations = (size_t)strtoul(argument + 13, NULL, 10);
		else if (strncmp(argument, "--filter=", 9) == 0)
			options->filter = argument + 9;
		else
		{
			fprintf(stderr, "ym_bench: unknown argument: %s\n", argument);
			exit(2);
		}
	}

	if (options->repetitions == 0 || options->operations == 0)
	{
		fprintf(stderr, "ym_bench: --repetitions and --operations must be at least 1\n");
		exit(2);
	}
}

int main(int argument_count, char** arguments)
{
	ym_bench_options_t options =
	{
		"all", 10, 100000, NULL
	};

	ym_bench_parse_arguments(argument_count, arguments, &options);

	/* Line buffered so progress is visible while the run is going. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	const int select_all_allocators = strcmp(options.allocator_name, "all") == 0;
	if (!select_all_allocators && ym_bench_find_allocator(options.allocator_name) == NULL)
	{
		fprintf(stderr, "ym_bench: unknown allocator: %s\n", options.allocator_name);
		return 2;
	}

	ym_bench_request_performance_cores();

	printf("row,benchmark,allocator,size,threads,repetitions,operations,"
		"median_ns_per_op,p95_ns_per_op,minimum_ns_per_op,median_ops_per_sec,peak_rss_kb\n");

	/* Row 3 precomputation, untimed: random sizes and a shuffled free
	 * order, both fixed seeds so runs are comparable. */
	const int row_three_selected =
		ym_bench_benchmark_selected(&options, "random_lifo") ||
		ym_bench_benchmark_selected(&options, "random_shuffled");
	size_t* random_sizes = NULL;
	size_t* shuffled_indices = NULL;
	if (row_three_selected)
	{
		random_sizes = malloc(options.operations * sizeof(size_t));
		shuffled_indices = malloc(options.operations * sizeof(size_t));
		if (random_sizes == NULL || shuffled_indices == NULL)
			ym_bench_fail("out of memory for the row 3 precomputation");

		ym_bench_random_t random;
		ym_bench_random_seed(&random, YM_BENCH_RANDOM_SIZES_SEED);
		for (size_t i = 0; i < options.operations; i++)
			random_sizes[i] = ym_bench_random_range(&random,
				YM_BENCH_RANDOM_SIZE_MINIMUM, YM_BENCH_RANDOM_SIZE_MAXIMUM);

		for (size_t i = 0; i < options.operations; i++)
			shuffled_indices[i] = i;
		ym_bench_random_seed(&random, YM_BENCH_SHUFFLE_ORDER_SEED);
		ym_bench_random_shuffle(&random, shuffled_indices, options.operations);
	}

	const size_t allocator_count = ym_bench_allocator_count();
	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = ym_bench_allocator_at(allocator_index);
		if (!select_all_allocators && strcmp(allocator->name, options.allocator_name) != 0)
			continue;

		/* Row 1: single-thread alloc, free, alloc/free cycle. */
		for (size_t size_index = 0; size_index < YM_BENCH_ARRAY_COUNT(row_one_sizes); size_index++)
		{
			size_t size = row_one_sizes[size_index];
			void** pointers = ym_bench_allocate_pointer_array(options.operations);
			ym_bench_run_context_t context =
			{
				allocator, pointers, size, options.operations, NULL, NULL, NULL
			};

			if (ym_bench_benchmark_selected(&options, "alloc"))
				ym_bench_run_and_report(1, "alloc", allocator->name, size, &context,
					ym_bench_allocate_repetition, options.repetitions, options.operations);
			if (ym_bench_benchmark_selected(&options, "free"))
				ym_bench_run_and_report(1, "free", allocator->name, size, &context,
					ym_bench_free_repetition, options.repetitions, options.operations);
			if (ym_bench_benchmark_selected(&options, "alloc_free_cycle"))
				ym_bench_run_and_report(1, "alloc_free_cycle", allocator->name, size, &context,
					ym_bench_alloc_free_cycle_repetition, options.repetitions, options.operations);

			free(pointers);
		}

		/* Row 2: fixed-size cache vs the system allocator, same sizes. */
		for (size_t size_index = 0; size_index < YM_BENCH_ARRAY_COUNT(row_two_sizes); size_index++)
		{
			size_t size = row_two_sizes[size_index];
			if (!ym_bench_benchmark_selected(&options, "fixed_alloc_free"))
				break;

			void** pointers = ym_bench_allocate_pointer_array(options.operations);

			ym_bench_run_context_t context =
			{
				allocator, pointers, size, options.operations, NULL, NULL, NULL
			};
			ym_bench_run_and_report(2, "fixed_alloc_free", allocator->name, size, &context,
				ym_bench_fixed_alloc_free_repetition, options.repetitions, options.operations);

			/* The slab_cache column only runs for --allocator=all. */
			if (select_all_allocators)
			{
				long page_size = sysconf(_SC_PAGESIZE);
				slab_cache_t* cache = slab_cache_create("ym_bench", (size_t)page_size,
					size, YM_BENCH_SLAB_CACHE_ALIGN, NULL, NULL);
				if (cache == NULL)
				{
					fprintf(stderr, "ym_bench: slab_cache_create failed for size %zu\n", size);
					return 1;
				}

				ym_bench_run_context_t slab_context =
				{
					NULL, pointers, size, options.operations, NULL, NULL, cache
				};
				ym_bench_run_and_report(2, "fixed_alloc_free", "slab_cache", size, &slab_context,
					ym_bench_fixed_alloc_free_repetition, options.repetitions, options.operations);

				slab_cache_destroy(cache);
			}

			free(pointers);
		}

		/* Row 3: random sizes 8 to 1024, LIFO and shuffled free order. */
		if (row_three_selected)
		{
			void** pointers = ym_bench_allocate_pointer_array(options.operations);

			if (ym_bench_benchmark_selected(&options, "random_lifo"))
			{
				ym_bench_run_context_t context =
				{
					allocator, pointers, 0, options.operations, random_sizes, shuffled_indices, NULL
				};
				ym_bench_run_and_report(3, "random_lifo", allocator->name, 0, &context,
					ym_bench_random_lifo_repetition, options.repetitions, options.operations);
			}

			if (ym_bench_benchmark_selected(&options, "random_shuffled"))
			{
				ym_bench_run_context_t context =
				{
					allocator, pointers, 0, options.operations, random_sizes, shuffled_indices, NULL
				};
				ym_bench_run_and_report(3, "random_shuffled", allocator->name, 0, &context,
					ym_bench_random_shuffled_repetition, options.repetitions, options.operations);
			}

			free(pointers);
		}
	}

	free(random_sizes);
	free(shuffled_indices);

	return 0;
}