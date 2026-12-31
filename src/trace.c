/* Feature macros before any system header: O_CLOEXEC and the POSIX
 * declarations it needs are hidden under strict -std=c11 otherwise. */
#define _DARWIN_C_SOURCE 1
#define _DEFAULT_SOURCE 1

#include "trace.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include "heap.h"
#include "platform/atomic.h"
#include "platform/lock.h"
#include "platform/os.h"

/* Allocation trace recorder (docs/DESIGN.md 13.2). Nothing here allocates:
 * buffers come from the platform layer, output goes through write(2), and
 * the file path comes from getenv, which does not allocate. The heap
 * buffer paths and the process-exit destructor are compiled only with
 * YM_TRACE; the rest is always available so the unit tests can drive a
 * buffer directly. */

/* Guards the global buffer, the header writes and the lazy file open. */
static ym_lock_t trace_lock = YM_LOCK_INITIALIZER;

/* Trace file: -2 not tried yet, -1 recording off, otherwise the open
 * descriptor. Protected by trace_lock. */
static int trace_file_descriptor = -2;

/* Global buffer for threads without a heap (&ym_empty_heap). Its records
 * carry thread 0; only used under YM_TRACE and under trace_lock. */
static ym_trace_buffer_t global_trace_buffer;

/* Thread numbers, 1, 2, ... in order of first record. */
static _Atomic(uint32_t) trace_thread_counter;

/* Size in bytes of one trace buffer's reserved allocation, rounded up to a
 * page so ym_os_reserve_aligned accepts it. */
size_t ym_trace_buffer_allocation_size(void)
{
	size_t size = (size_t)YM_TRACE_BUFFER_RECORDS * sizeof(ym_trace_record_t);
	size_t page_size = ym_os_page_size();
	return (size + page_size - 1) & ~(page_size - 1);
}

/* Fresh zeroed reservation for one trace buffer; NULL on failure. */
void* ym_trace_buffer_reserve(void)
{
	return ym_os_reserve_aligned(ym_trace_buffer_allocation_size(), ym_os_page_size());
}

static uint32_t trace_next_thread_number(void)
{
	/* relaxed: the counter only needs to hand out unique numbers, no
	 * ordering with the records themselves */
	return ym_atomic_fetch_add_relaxed(&trace_thread_counter, 1) + 1;
}

/* Writes data in full, looping on partial writes and retrying EINTR. A
 * failed write leaves the file in an unknown state; recording is best
 * effort and never blocks the allocator. */
static void trace_write_all(int file_descriptor, const void* data, size_t size)
{
	const char* bytes = (const char*)data;
	while (size > 0)
	{
		ssize_t written = write(file_descriptor, bytes, size);
		if (written < 0)
		{
			if (errno == EINTR)
				continue;
			return;
		}
		bytes += (size_t)written;
		size -= (size_t)written;
	}
}

static void trace_fill_record(ym_trace_buffer_t* buffer, uint8_t operation, uint64_t pointer, uint64_t argument, uint64_t size)
{
	ym_trace_record_t* record = &buffer->records[buffer->count];
	record->timestamp = ym_os_now_nanoseconds();
	record->pointer = pointer;
	record->argument = argument;
	record->size = size;
	record->thread = buffer->thread;
	record->operation = operation;
	record->padding[0] = 0;
	record->padding[1] = 0;
	record->padding[2] = 0;
	buffer->count++;
}

/* Writes the header and the buffered records. Caller holds trace_lock. */
static void trace_flush_locked(ym_trace_buffer_t* buffer, int file_descriptor)
{
	if (buffer->count == 0)
		return;
	if (lseek(file_descriptor, 0, SEEK_CUR) == 0)
	{
		ym_trace_header_t header;
		__builtin_memcpy(header.magic, YM_TRACE_MAGIC, 8);
		header.record_size = (uint32_t)sizeof(ym_trace_record_t);
		header.reserved = 0;
		trace_write_all(file_descriptor, &header, sizeof(header));
	}
	trace_write_all(file_descriptor, buffer->records, (size_t)buffer->count * sizeof(ym_trace_record_t));
	buffer->count = 0;
}

/* Opens YM_TRACE_FILE on first use. Caller holds trace_lock. */
static int trace_file_locked(void)
{
	if (trace_file_descriptor != -2)
		return trace_file_descriptor;
	const char* path = getenv("YM_TRACE_FILE");
	if (path == NULL || path[0] == '\0')
	{
		trace_file_descriptor = -1;
		return -1;
	}
	trace_file_descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (trace_file_descriptor < 0)
		trace_file_descriptor = -1;
	return trace_file_descriptor;
}

int ym_trace_file_descriptor(void)
{
	ym_lock_acquire(&trace_lock);
	int file_descriptor = trace_file_locked();
	ym_lock_release(&trace_lock);
	return file_descriptor;
}

void ym_trace_buffer_append(ym_trace_buffer_t* buffer, int file_descriptor, uint8_t operation, uint64_t pointer, uint64_t argument, uint64_t size)
{
	if (buffer == NULL)
		return;
	if (buffer->count >= buffer->capacity)
		ym_trace_buffer_flush(buffer, file_descriptor);
	if (buffer->thread == 0)
		buffer->thread = trace_next_thread_number();
	trace_fill_record(buffer, operation, pointer, argument, size);
}

void ym_trace_buffer_flush(ym_trace_buffer_t* buffer, int file_descriptor)
{
	if (buffer == NULL || file_descriptor < 0)
		return;
	ym_lock_acquire(&trace_lock);
	trace_flush_locked(buffer, file_descriptor);
	ym_lock_release(&trace_lock);
}

#if YM_TRACE
/* Reserves the global buffer's records on first use. Caller holds
 * trace_lock. */
static int trace_global_ready(void)
{
	if (global_trace_buffer.records != NULL)
		return 1;
	global_trace_buffer.records = ym_trace_buffer_reserve();
	if (global_trace_buffer.records == NULL)
		return 0;
	global_trace_buffer.capacity = YM_TRACE_BUFFER_RECORDS;
	return 1;
}
#endif

void ym_trace_record(uint8_t operation, uint64_t pointer, uint64_t argument, uint64_t size)
{
#if YM_TRACE
	int file_descriptor = ym_trace_file_descriptor();
	if (file_descriptor < 0)
		return;
	ym_heap_t* heap = ym_heap_thread();
	if (heap != &ym_empty_heap)
	{
		/* Owner thread only: no lock for the append; a full buffer
		 * flushes under the global trace lock inside. */
		if (heap->trace.count >= heap->trace.capacity)
			ym_trace_buffer_flush(&heap->trace, file_descriptor);
		if (heap->trace.thread == 0)
			heap->trace.thread = trace_next_thread_number();
		trace_fill_record(&heap->trace, operation, pointer, argument, size);
		return;
	}
	ym_lock_acquire(&trace_lock);
	if (!trace_global_ready())
	{
		ym_lock_release(&trace_lock);
		return;
	}
	if (global_trace_buffer.count >= global_trace_buffer.capacity)
		trace_flush_locked(&global_trace_buffer, file_descriptor);
	trace_fill_record(&global_trace_buffer, operation, pointer, argument, size);
	ym_lock_release(&trace_lock);
#else
	(void)operation;
	(void)pointer;
	(void)argument;
	(void)size;
#endif
}

void ym_trace_flush_all(void)
{
	int file_descriptor = ym_trace_file_descriptor();
	if (file_descriptor < 0)
		return;
#if YM_TRACE
	ym_heap_t* heap = ym_heap_thread();
	if (heap != &ym_empty_heap)
		ym_trace_buffer_flush(&heap->trace, file_descriptor);
#endif
	ym_lock_acquire(&trace_lock);
	if (global_trace_buffer.records != NULL)
		trace_flush_locked(&global_trace_buffer, file_descriptor);
	ym_lock_release(&trace_lock);
}

#if YM_TRACE
/* Process-exit safety net (docs/DESIGN.md 13.2): threads that never exit
 * cleanly still get their global buffer on disk. */
__attribute__((destructor))
static void ym_trace_process_exit_flush(void)
{
	ym_trace_flush_all();
}
#endif