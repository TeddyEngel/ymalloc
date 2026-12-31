#ifndef YM_TRACE_FORMAT_H
#define YM_TRACE_FORMAT_H

#include <stdint.h>

/* Trace file format (docs/DESIGN.md 13.1). Shared by the recorder and the
 * tools. A trace file starts with a 16-byte header, then fixed 40-byte
 * records in the order they were flushed. */

#define YM_TRACE_MAGIC "YMTRACE1"

/* Operation codes stored in ym_trace_record_t.operation. */
#define YM_TRACE_MALLOC 1
#define YM_TRACE_FREE 2
#define YM_TRACE_REALLOC 3
#define YM_TRACE_CALLOC 4
#define YM_TRACE_ALIGNED 5

typedef struct ym_trace_header_s
{
	char magic[8];            /* "YMTRACE1" */
	uint32_t record_size;     /* sizeof(ym_trace_record_t) == 40 */
	uint32_t reserved;
} ym_trace_header_t;

typedef struct ym_trace_record_s
{
	uint64_t timestamp;       /* monotonic nanoseconds */
	uint64_t pointer;         /* result for allocations (0 on failure), argument for free */
	uint64_t argument;        /* realloc: old pointer; aligned: alignment; else 0 */
	uint64_t size;            /* requested size (calloc: count * size); free: 0 */
	uint32_t thread;          /* small thread number, 1, 2, ... in order of first record */
	uint8_t operation;        /* YM_TRACE_MALLOC 1, FREE 2, REALLOC 3, CALLOC 4, ALIGNED 5 */
	uint8_t padding[3];
} ym_trace_record_t;

_Static_assert(sizeof(ym_trace_header_t) == 16, "ym_trace_header_t must be 16 bytes");
_Static_assert(sizeof(ym_trace_record_t) == 40, "ym_trace_record_t must be 40 bytes");

#endif