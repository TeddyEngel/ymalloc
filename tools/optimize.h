#ifndef YM_OPTIMIZE_H
#define YM_OPTIMIZE_H

#include <stddef.h>
#include <stdint.h>

#include "replay.h"
#include "trace_file.h"

typedef struct ym_size_histogram_s
{
	uint64_t* sizes;
	uint64_t* counts;
	size_t count;
	uint64_t granularity;
} ym_size_histogram_t;

/* Adds every MALLOC/CALLOC/ALIGNED/REALLOC size of the trace that is between
   1 and YM_MEDIUM_SIZE_MAXIMUM. */
int ym_size_histogram_add_trace(ym_size_histogram_t* histogram, const ym_trace_t* trace);

/* Rounds every size up (8 for sizes <= 8, else multiple of 16), merges equal
   sizes, sorts ascending, then doubles the granularity (16, 32, ...) and
   re-rounds while more than 4096 distinct sizes remain. */
int ym_size_histogram_finalize(ym_size_histogram_t* histogram);

void ym_size_histogram_destroy(ym_size_histogram_t* histogram);

uint64_t ym_span_bytes(uint64_t class_size, uint64_t slab_size);

/* Waste of serving the histogram with ascending classes (each size goes to
   the smallest class >= it; sizes above the largest class are skipped):
   sum over classes of internal waste + tail(c) * slabs, as in DESIGN 13.5. */
double ym_classes_waste(const ym_size_histogram_t* histogram, const uint64_t* classes, size_t class_count, uint64_t slab_size);

/* DP: at most class_limit classes chosen among the histogram sizes, the
   largest histogram size always included, minimising the same waste.
   Writes ascending classes, returns how many (<= class_limit; all sizes when
   count <= class_limit). */
size_t ym_optimize_classes(const ym_size_histogram_t* histogram, size_t class_limit, uint64_t slab_size, uint64_t* classes);

/* Per size-class statistics over a replay plan (docs/DESIGN.md 13.6). */
typedef struct ym_class_statistics_s
{
	uint64_t requests;
	uint64_t frees;
	uint64_t cross_thread_frees;
	uint64_t median_lifetime; /* in events; 0 when the class has no frees */
} ym_class_statistics_t;

/* Fills statistics[0..YM_SIZE_CLASS_COUNT - 1] from a prepared plan. Every
   MALLOC/CALLOC/ALIGNED/REALLOC event with a size between 1 and
   YM_MEDIUM_SIZE_MAXIMUM adds one request on ym_size_class_of(size). Every
   FREE or REALLOC event whose dependency points at an event with such a size
   adds one free on that class, one cross-thread free when the consumer's
   thread differs from the producer's thread, and records lifetime = consumer
   event index - producer event index. median_lifetime is the median of the
   class lifetimes: the middle value for an odd count, the integer average of
   the two middle values for an even count, 0 when there are none. Returns 0
   on success, -1 on a bad argument or out of memory. */
int ym_class_statistics_compute(const ym_replay_plan_t* plan, ym_class_statistics_t* statistics);

/* Strategy suggestion for one class (docs/DESIGN.md 13.6): 'C' when frees > 0
   and cross_thread_frees * 2 > frees; else 'B' when the class size is above
   8192 and requests * 200 < total_requests; else 'A'. */
char ym_class_suggest_strategy(const ym_class_statistics_t* statistics, unsigned class_index, uint64_t total_requests);

#endif /* YM_OPTIMIZE_H */