#ifndef YM_TRACE_H
#define YM_TRACE_H

#include <stddef.h>
#include <stdint.h>

#include "trace_format.h"

/* Allocation trace recorder (docs/DESIGN.md 13.2). The recorder never
 * allocates: buffers come from the platform layer, output goes through
 * write(2), and the file descriptor comes from getenv("YM_TRACE_FILE"). */

/* Number of records one trace buffer holds before it flushes. */
#define YM_TRACE_BUFFER_RECORDS 4096

typedef struct ym_trace_buffer_s
{
	ym_trace_record_t* records;
	uint32_t count;
	uint32_t capacity;
	uint32_t thread;              /* thread number, assigned at the first append; 0 for the global buffer */
} ym_trace_buffer_t;

/* Appends one record; flushes the buffer first when it is full. The buffer
 * is owner-thread only (a heap buffer) or guarded by the global trace lock
 * (the global buffer); the function itself takes no lock. */
void ym_trace_buffer_append(ym_trace_buffer_t* buffer, int file_descriptor, uint8_t operation, uint64_t pointer, uint64_t argument, uint64_t size);

/* Writes the header (when the file position is 0) and the buffered records
 * to file_descriptor under the global trace lock with write(2), then resets
 * count. Does nothing when the buffer is empty or the descriptor is
 * negative. */
void ym_trace_buffer_flush(ym_trace_buffer_t* buffer, int file_descriptor);

/* Records one operation for the calling thread: its heap buffer when the
 * thread has one, the global buffer under the global trace lock otherwise.
 * A no-op when YM_TRACE_FILE is unset or cannot be opened. */
void ym_trace_record(uint8_t operation, uint64_t pointer, uint64_t argument, uint64_t size);

/* Flushes the calling thread's buffer and the global buffer. Used by tests
 * and by the process-exit destructor. */
void ym_trace_flush_all(void);

/* The trace file descriptor: opened lazily from YM_TRACE_FILE. Returns -1
 * when recording is off (variable unset or open failed). */
int ym_trace_file_descriptor(void);

/* Size in bytes of one trace buffer's reserved allocation (records rounded
 * up to a page), and a fresh zeroed reservation of that size. NULL on
 * failure. */
size_t ym_trace_buffer_allocation_size(void);
void* ym_trace_buffer_reserve(void);

#endif