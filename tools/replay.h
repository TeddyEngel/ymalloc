#ifndef YM_REPLAY_H
#define YM_REPLAY_H

#include <stddef.h>
#include <stdint.h>

#include "bench_allocator.h"
#include "trace_file.h"
#include "trace_format.h"

/* Replays a recorded allocation trace against an allocator (docs/DESIGN.md
 * 13.2). prepare() resolves every free and realloc to the event that
 * produced its pointer; run() then replays the events on one thread per
 * traced thread, waiting on the producing result whenever a later event
 * consumes it. */

typedef struct ym_replay_plan_s
{
	const ym_trace_record_t* records;   /* sorted by timestamp, borrowed */
	size_t count;
	int64_t* dependency;                /* per event: index of the event whose result this event frees/reallocs, -1 if none */
	uint32_t thread_count;              /* replay threads = number of distinct trace thread numbers */
	uint32_t* thread_of_event;          /* per event: replay thread 0..thread_count-1 (distinct trace thread numbers in order of first appearance) */
	size_t dropped;                     /* frees/reallocs whose pointer had no live allocation */
} ym_replay_plan_t;

/* Builds the dependency plan from a trace sorted by timestamp. Returns 0
 * on success, -1 on a bad argument or out of memory. */
int ym_replay_prepare(const ym_trace_t* sorted_trace, ym_replay_plan_t* plan);

/* Frees the arrays owned by the plan. The records stay owned by the trace. */
void ym_replay_plan_destroy(ym_replay_plan_t* plan);

/* Replays once with the allocator; returns elapsed nanoseconds, 0 on
 * failure. */
uint64_t ym_replay_run(const ym_replay_plan_t* plan, const ym_bench_allocator_t* allocator);

#endif /* YM_REPLAY_H */