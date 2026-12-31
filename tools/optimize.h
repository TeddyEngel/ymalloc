#ifndef YM_OPTIMIZE_H
#define YM_OPTIMIZE_H

#include <stddef.h>
#include <stdint.h>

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

#endif /* YM_OPTIMIZE_H */