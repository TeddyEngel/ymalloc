#ifndef YM_TRACE_FILE_H
#define YM_TRACE_FILE_H

#include <stddef.h>

#include "trace_format.h"

/* Trace file loading and writing for the tools (docs/DESIGN.md 13.1). */

typedef struct ym_trace_s
{
	ym_trace_record_t* records;
	size_t count;
} ym_trace_t;

/* Reads the header and all records from path. Returns 0 on success and -1
 * on any error, including a bad magic or record size. */
int ym_trace_load(const char* path, ym_trace_t* trace);

/* Writes the header and all records to path. Returns 0 on success, -1 on
 * error. */
int ym_trace_write(const char* path, const ym_trace_record_t* records, size_t count);

/* Sorts the records by timestamp with a stable merge sort, so records with
 * equal timestamps keep their file order. */
void ym_trace_sort_by_timestamp(ym_trace_t* trace);

/* Frees the records owned by the trace. */
void ym_trace_destroy(ym_trace_t* trace);

#endif