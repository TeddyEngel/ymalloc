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
#include "bench_limits.h"
#include "bench_random.h"
#include "bench_rows_single.h"
#include "bench_rows_threads.h"
#include "bench_statistics.h"
#include "bench_timing.h"
#include "ymalloc.h"

/* Rows 1 to 9 of the benchmark matrix in PLAN.md section 7. Rows 10 to 12
 * come with later sessions. */

#define YM_BENCH_THREADS 1
#define YM_BENCH_RANDOM_SIZE_MINIMUM 8
#define YM_BENCH_RANDOM_SIZE_MAXIMUM 1024
#define YM_BENCH_RANDOM_SIZES_SEED 42
#define YM_BENCH_SHUFFLE_ORDER_SEED 43

/* Row 3 keeps objects of random sizes 8 to 1024 live; the live-byte cap
 * uses the largest possible object size, not the 516 B mean. */
#define YM_BENCH_ROW_THREE_CAP_SIZE 1024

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
	int steady_rss; /* 1: print steady_rss_kb= on stderr at the end */
} ym_bench_options_t;

typedef struct ym_bench_run_context_s
{
	const ym_bench_allocator_t* allocator;
	void** pointers; /* sized to operations, owned by the caller */
	size_t size; /* 0 for row 3, sizes come from random_sizes */
	size_t operations;
	const size_t* random_sizes; /* row 3 only */
	const size_t* shuffled_indices; /* row 3 only */
	ym_cache_t* ym_cache; /* row 2 ym_cache column only */
} ym_bench_run_context_t;

/* One competitor for a (benchmark, size) group: the CSV allocator column
 * name and the run context. Its samples live in the samples array handed
 * out by ym_bench_run_and_report. */
typedef struct ym_bench_participant_s
{
	const char* name;
	ym_bench_run_context_t context;
} ym_bench_participant_t;

typedef double (*ym_bench_repetition_function)(void* run_context);

static void ym_bench_touch_pointer(void* pointer, size_t index)
{
	((volatile char*)pointer)[0] = (char)index;
	ym_bench_sink ^= (uintptr_t)pointer;
}

static void* ym_bench_context_allocate(const ym_bench_run_context_t* context)
{
	if (context->ym_cache != NULL)
		return ym_cache_alloc(context->ym_cache);
	return context->allocator->allocate(context->size);
}

static void ym_bench_context_release(const ym_bench_run_context_t* context, void* pointer)
{
	if (context->ym_cache != NULL)
	{
		ym_cache_free(context->ym_cache, pointer);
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

/* Probes one allocation of the size through the allocator; returns 0 when
 * the allocator cannot serve it (NULL), releasing the probe otherwise. */
static int ym_bench_allocator_supports_size(const ym_bench_allocator_t* allocator, size_t size)
{
	void* probe = allocator->allocate(size);
	if (probe == NULL)
		return 0;
	allocator->release(probe);
	return 1;
}

/* One untimed warm-up repetition per participant, then `repetitions` timed
 * repetitions that alternate between the participants, so frequency and
 * thermal drift cannot favour one of them, then one CSV line per participant
 * built from ym_bench_summarize. `operations` sizes the pointer array and is
 * the CSV operations column. When `prefault_pointers` is set, the pointer
 * array is zeroed (untimed) before every timed repetition. */
static void ym_bench_run_and_report(int row, const char* benchmark,
	ym_bench_participant_t* participants, size_t participant_count,
	ym_bench_repetition_function repetition, size_t repetitions,
	size_t operations, int prefault_pointers)
{
	double* samples = calloc(participant_count * repetitions, sizeof(double));
	if (samples == NULL)
		ym_bench_fail("out of memory for the samples");

	for (size_t participant_index = 0; participant_index < participant_count; participant_index++)
		(void)repetition((void*)&participants[participant_index].context);

	for (size_t repetition_index = 0; repetition_index < repetitions; repetition_index++)
	{
		for (size_t participant_index = 0; participant_index < participant_count; participant_index++)
		{
			ym_bench_participant_t* participant = &participants[participant_index];
			if (prefault_pointers)
				memset(participant->context.pointers, 0, operations * sizeof(void*));
			samples[participant_index * repetitions + repetition_index] =
				repetition((void*)&participant->context);
		}
	}

	for (size_t participant_index = 0; participant_index < participant_count; participant_index++)
	{
		ym_bench_participant_t* participant = &participants[participant_index];
		ym_bench_summary_t summary;
		ym_bench_summarize(&samples[participant_index * repetitions], repetitions, &summary);

		double operations_per_second = 1.0e9 / summary.median;
		long peak_rss_kilobytes = ym_bench_peak_rss_kilobytes();

		printf("%d,%s,%s,%zu,%d,%zu,%zu,%.2f,%.2f,%.2f,%.0f,%ld\n",
			row, benchmark, participant->name, participant->context.size, YM_BENCH_THREADS,
			repetitions, operations, summary.median, summary.percentile_95,
			summary.minimum, operations_per_second, peak_rss_kilobytes);
	}

	free(samples);
}

/* Row 1 row: one participant per selected allocator sharing a pointer array
 * sized to `operations`. `operations` is already the effective count, capped
 * or not by the caller. */
static void ym_bench_run_row_one(int row, const char* benchmark, size_t size,
	ym_bench_repetition_function repetition, const ym_bench_options_t* options,
	int select_all_allocators, size_t operations, int prefault_pointers)
{
	const size_t allocator_count = ym_bench_allocator_count();
	ym_bench_participant_t* participants = malloc(allocator_count * sizeof(*participants));
	if (participants == NULL)
		ym_bench_fail("out of memory for the benchmark participants");

	void** pointers = ym_bench_allocate_pointer_array(operations);

	size_t participant_count = 0;
	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = ym_bench_allocator_at(allocator_index);
		if (!select_all_allocators && strcmp(allocator->name, options->allocator_name) != 0)
			continue;
		if (!ym_bench_allocator_supports_size(allocator, size))
			continue;

		ym_bench_run_context_t context =
		{
			allocator, pointers, size, operations, NULL, NULL, NULL
		};
		participants[participant_count].name = allocator->name;
		participants[participant_count].context = context;
		participant_count++;
	}

	ym_bench_run_and_report(row, benchmark, participants, participant_count,
		repetition, options->repetitions, operations, prefault_pointers);

	free(participants);
	free(pointers);
}

/* Row 3 row: one participant per selected allocator; the context carries the
 * random sizes and the shuffled free order, the reported size is 0. */
static void ym_bench_run_row_three(const char* benchmark,
	ym_bench_repetition_function repetition, const ym_bench_options_t* options,
	int select_all_allocators, void** pointers, const size_t* random_sizes,
	const size_t* shuffled_indices, size_t operations)
{
	const size_t allocator_count = ym_bench_allocator_count();
	ym_bench_participant_t* participants = malloc(allocator_count * sizeof(*participants));
	if (participants == NULL)
		ym_bench_fail("out of memory for the benchmark participants");

	size_t participant_count = 0;
	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = ym_bench_allocator_at(allocator_index);
		if (!select_all_allocators && strcmp(allocator->name, options->allocator_name) != 0)
			continue;

		ym_bench_run_context_t context =
		{
			allocator, pointers, 0, operations, random_sizes, shuffled_indices, NULL
		};
		participants[participant_count].name = allocator->name;
		participants[participant_count].context = context;
		participant_count++;
	}

	ym_bench_run_and_report(3, benchmark, participants, participant_count,
		repetition, options->repetitions, operations, 1);

	free(participants);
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
		else if (strcmp(argument, "--steady-rss") == 0)
			options->steady_rss = 1;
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
		"all", 10, 100000, NULL, 0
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
	 * order, both fixed seeds so runs are comparable. The arrays are sized
	 * to the effective (capped) operation count of the row. */
	const int row_three_selected =
		ym_bench_benchmark_selected(&options, "random_lifo") ||
		ym_bench_benchmark_selected(&options, "random_shuffled");
	size_t* random_sizes = NULL;
	size_t* shuffled_indices = NULL;
	size_t row_three_operations = 0;
	if (row_three_selected)
	{
		row_three_operations = ym_bench_effective_operations(options.operations,
			YM_BENCH_ROW_THREE_CAP_SIZE);

		random_sizes = malloc(row_three_operations * sizeof(size_t));
		shuffled_indices = malloc(row_three_operations * sizeof(size_t));
		if (random_sizes == NULL || shuffled_indices == NULL)
			ym_bench_fail("out of memory for the row 3 precomputation");

		ym_bench_random_t random;
		ym_bench_random_seed(&random, YM_BENCH_RANDOM_SIZES_SEED);
		for (size_t i = 0; i < row_three_operations; i++)
			random_sizes[i] = ym_bench_random_range(&random,
				YM_BENCH_RANDOM_SIZE_MINIMUM, YM_BENCH_RANDOM_SIZE_MAXIMUM);

		for (size_t i = 0; i < row_three_operations; i++)
			shuffled_indices[i] = i;
		ym_bench_random_seed(&random, YM_BENCH_SHUFFLE_ORDER_SEED);
		ym_bench_random_shuffle(&random, shuffled_indices, row_three_operations);
	}

	/* Row 1: single-thread alloc, free, alloc/free cycle. The alloc and
	 * free rows keep every object live, so their operation count is capped
	 * by the live-byte budget; the cycle keeps one object live at a time
	 * and is not capped. */
	for (size_t size_index = 0; size_index < YM_BENCH_ARRAY_COUNT(row_one_sizes); size_index++)
	{
		size_t size = row_one_sizes[size_index];

		if (ym_bench_benchmark_selected(&options, "alloc"))
			ym_bench_run_row_one(1, "alloc", size, ym_bench_allocate_repetition,
				&options, select_all_allocators,
				ym_bench_effective_operations(options.operations, size), 1);
		if (ym_bench_benchmark_selected(&options, "free"))
			ym_bench_run_row_one(1, "free", size, ym_bench_free_repetition,
				&options, select_all_allocators,
				ym_bench_effective_operations(options.operations, size), 1);
		if (ym_bench_benchmark_selected(&options, "alloc_free_cycle"))
			ym_bench_run_row_one(1, "alloc_free_cycle", size,
				ym_bench_alloc_free_cycle_repetition, &options, select_all_allocators,
				options.operations, 0);
	}

	/* Row 2: fixed-size cache vs the system allocator, same sizes. One
	 * participant per selected allocator plus the ym_cache column, which
	 * only runs for --allocator=all. */
	for (size_t size_index = 0; size_index < YM_BENCH_ARRAY_COUNT(row_two_sizes); size_index++)
	{
		size_t size = row_two_sizes[size_index];
		if (!ym_bench_benchmark_selected(&options, "fixed_alloc_free"))
			break;

		size_t operations = ym_bench_effective_operations(options.operations, size);
		void** pointers = ym_bench_allocate_pointer_array(operations);

		const size_t allocator_count = ym_bench_allocator_count();
		ym_bench_participant_t* participants =
			malloc((allocator_count + 1) * sizeof(*participants));
		if (participants == NULL)
			ym_bench_fail("out of memory for the benchmark participants");

		size_t participant_count = 0;
		for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
		{
			const ym_bench_allocator_t* allocator = ym_bench_allocator_at(allocator_index);
			if (!select_all_allocators && strcmp(allocator->name, options.allocator_name) != 0)
				continue;

			ym_bench_run_context_t context =
			{
				allocator, pointers, size, operations, NULL, NULL, NULL
			};
			participants[participant_count].name = allocator->name;
			participants[participant_count].context = context;
			participant_count++;
		}

		ym_cache_t* cache = NULL;
		if (select_all_allocators)
		{
			cache = ym_cache_create("ym_cache", size, 8, NULL, NULL);
			if (cache == NULL)
			{
				fprintf(stderr, "ym_bench: ym_cache_create failed for size %zu\n", size);
				return 1;
			}

			ym_bench_run_context_t context =
			{
				NULL, pointers, size, operations, NULL, NULL, cache
			};
			participants[participant_count].name = "ym_cache";
			participants[participant_count].context = context;
			participant_count++;
		}

		ym_bench_run_and_report(2, "fixed_alloc_free", participants, participant_count,
			ym_bench_fixed_alloc_free_repetition, options.repetitions, operations, 0);

		if (cache != NULL)
			ym_cache_destroy(cache);
		free(participants);
		free(pointers);
	}

	/* Row 3: random sizes 8 to 1024, LIFO and shuffled free order. */
	if (row_three_selected)
	{
		void** pointers = ym_bench_allocate_pointer_array(row_three_operations);

		if (ym_bench_benchmark_selected(&options, "random_lifo"))
			ym_bench_run_row_three("random_lifo", ym_bench_random_lifo_repetition,
				&options, select_all_allocators, pointers, random_sizes,
				shuffled_indices, row_three_operations);

		if (ym_bench_benchmark_selected(&options, "random_shuffled"))
			ym_bench_run_row_three("random_shuffled", ym_bench_random_shuffled_repetition,
				&options, select_all_allocators, pointers, random_sizes,
				shuffled_indices, row_three_operations);

		free(pointers);
	}

	free(random_sizes);
	free(shuffled_indices);

	/* Rows 4 to 9: the multi-threaded and single-threaded rows, each
	 * checking the filter itself. */
	ym_bench_threads_row_options_t threads_options =
	{
		options.filter, options.allocator_name, options.repetitions, options.operations
	};
	ym_bench_run_thread_scaling_rows(&threads_options);
	ym_bench_run_producer_consumer_rows(&threads_options);
	ym_bench_run_larson_rows(&threads_options);
	ym_bench_run_cache_thrash_rows(&threads_options);
	ym_bench_run_cache_scratch_rows(&threads_options);
	ym_bench_run_realloc_growth_rows(&threads_options);
	ym_bench_run_large_rows(&threads_options);

	if (options.steady_rss)
		fprintf(stderr, "steady_rss_kb=%ld\n", ym_bench_current_rss_kilobytes());

	return 0;
}