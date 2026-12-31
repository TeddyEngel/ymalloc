#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench_allocator.h"
#include "bench_statistics.h"
#include "bench_timing.h"
#include "heap.h"
#include "replay.h"
#include "segment.h"
#include "trace_file.h"

/* Command line front end for the trace replay (docs/DESIGN.md 13.2). */

#define YM_REPLAY_DEFAULT_REPETITIONS 5
#define YM_REPLAY_CSV_ROW 11

typedef struct ym_replay_options_s
{
	const char* allocator_name; /* "all", "system" or "ymalloc" */
	size_t repetitions;
	int steady_rss; /* 1: print steady_rss_kb= on stderr at the end */
} ym_replay_options_t;

static void ym_replay_print_usage(const char* program_name)
{
	fprintf(stderr, "usage: %s <trace> [--allocator=system|ymalloc|all] "
		"[--repetitions=N] [--steady-rss]\n", program_name);
}

/* Copies the trace file name without its directory and extension. */
static char* ym_replay_trace_name(const char* path)
{
	const char* slash = strrchr(path, '/');
	const char* name = slash != NULL ? slash + 1 : path;
	const char* dot = strrchr(name, '.');

	size_t length = (dot != NULL && dot != name) ? (size_t) (dot - name) : strlen(name);

	char* copy = malloc(length + 1);
	if (copy == NULL)
		return NULL;
	memcpy(copy, name, length);
	copy[length] = '\0';
	return copy;
}

int main(int argument_count, char** arguments)
{
	if (argument_count < 2)
	{
		ym_replay_print_usage(arguments[0]);
		return 1;
	}

	ym_replay_options_t options = { "all", YM_REPLAY_DEFAULT_REPETITIONS, 0 };

	for (int argument_index = 2; argument_index < argument_count; argument_index++)
	{
		const char* argument = arguments[argument_index];
		if (strncmp(argument, "--allocator=", 12) == 0)
			options.allocator_name = argument + 12;
		else if (strncmp(argument, "--repetitions=", 14) == 0)
			options.repetitions = (size_t) strtoull(argument + 14, NULL, 10);
		else if (strcmp(argument, "--steady-rss") == 0)
			options.steady_rss = 1;
		else
		{
			ym_replay_print_usage(arguments[0]);
			return 1;
		}
	}

	const char* trace_path = arguments[1];

	if (options.repetitions == 0)
	{
		fprintf(stderr, "ym_replay: --repetitions must be at least 1\n");
		return 1;
	}

	const int select_all_allocators = strcmp(options.allocator_name, "all") == 0;
	if (!select_all_allocators && ym_bench_find_allocator(options.allocator_name) == NULL)
	{
		fprintf(stderr, "ym_replay: unknown allocator: %s\n", options.allocator_name);
		return 1;
	}

	ym_trace_t trace;
	if (ym_trace_load(trace_path, &trace) != 0)
	{
		fprintf(stderr, "ym_replay: failed to load trace: %s\n", trace_path);
		return 1;
	}

	ym_trace_sort_by_timestamp(&trace);

	ym_replay_plan_t plan;
	if (ym_replay_prepare(&trace, &plan) != 0)
	{
		fprintf(stderr, "ym_replay: failed to prepare the replay plan\n");
		ym_trace_destroy(&trace);
		return 1;
	}

	if (plan.count == 0)
	{
		fprintf(stderr, "ym_replay: trace has no records: %s\n", trace_path);
		ym_replay_plan_destroy(&plan);
		ym_trace_destroy(&trace);
		return 1;
	}

	if (plan.dropped > 0)
		fprintf(stderr, "ym_replay: %zu dropped event(s): free or realloc without a live allocation\n",
			plan.dropped);

	char* trace_name = ym_replay_trace_name(trace_path);
	if (trace_name == NULL)
	{
		fprintf(stderr, "ym_replay: out of memory\n");
		ym_replay_plan_destroy(&plan);
		ym_trace_destroy(&trace);
		return 1;
	}

	ym_bench_request_performance_cores();

	/* Line buffered so progress is visible while the run is going. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	printf("row,benchmark,allocator,size,threads,repetitions,operations,"
		"median_ns_per_op,p95_ns_per_op,minimum_ns_per_op,median_ops_per_sec,peak_rss_kb\n");

	const size_t allocator_count = select_all_allocators ? ym_bench_allocator_count() : 1;
	int exit_code = 0;

	for (size_t allocator_index = 0; allocator_index < allocator_count; allocator_index++)
	{
		const ym_bench_allocator_t* allocator = select_all_allocators
			? ym_bench_allocator_at(allocator_index)
			: ym_bench_find_allocator(options.allocator_name);

		if (allocator == NULL)
		{
			fprintf(stderr, "ym_replay: unknown allocator: %s\n", options.allocator_name);
			exit_code = 1;
			break;
		}

		/* One warm-up run, then the timed repetitions. */
		ym_replay_run(&plan, allocator);

		double* samples = malloc(options.repetitions * sizeof(double));
		if (samples == NULL)
		{
			fprintf(stderr, "ym_replay: out of memory\n");
			exit_code = 1;
			break;
		}

		for (size_t repetition_index = 0; repetition_index < options.repetitions; repetition_index++)
		{
			uint64_t elapsed_nanoseconds = ym_replay_run(&plan, allocator);
			if (elapsed_nanoseconds == 0)
			{
				fprintf(stderr, "ym_replay: replay failed with allocator %s\n", allocator->name);
				exit_code = 1;
				break;
			}
			samples[repetition_index] = (double) elapsed_nanoseconds / (double) plan.count;
		}

		if (exit_code != 0)
		{
			free(samples);
			break;
		}

		ym_bench_summary_t summary;
		ym_bench_summarize(samples, options.repetitions, &summary);
		free(samples);

		double events_per_second = 1.0e9 / summary.median;
		long peak_rss_kilobytes = ym_bench_peak_rss_kilobytes();

		printf("%d,replay_%s,%s,0,%u,%zu,%zu,%.2f,%.2f,%.2f,%.0f,%ld\n",
			YM_REPLAY_CSV_ROW, trace_name, allocator->name, plan.thread_count,
			options.repetitions, plan.count, summary.median, summary.percentile_95,
			summary.minimum, events_per_second, peak_rss_kilobytes);
	}

	if (options.steady_rss)
		fprintf(stderr, "steady_rss_kb=%ld\n", ym_bench_current_rss_kilobytes());

	free(trace_name);
	ym_replay_plan_destroy(&plan);
	ym_trace_destroy(&trace);
	return exit_code;
}