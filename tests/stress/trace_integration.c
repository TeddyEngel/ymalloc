/* Feature macros before any system header: O_CLOEXEC and the POSIX
 * declarations it needs are hidden under strict -std=c11 otherwise. */
#define _DARWIN_C_SOURCE 1
#define _DEFAULT_SOURCE 1

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "trace.h"
#include "ymalloc.h"

/* Trace integration test (docs/DESIGN.md 13.1 and 13.2): runs the public
 * API against the ymalloc_core_trace build, flushes, and checks the file.
 * The main thread records first, so it is thread number 1. */

static char trace_path[] = "/tmp/ymalloc_trace_integration_XXXXXX";

static void* second_thread_main(void* argument)
{
	(void)argument;
	void* pointer = ym_malloc(256);
	ym_free(pointer);
	return NULL;
}

struct expected_record_s
{
	uint8_t operation;
	uint64_t pointer;
	uint64_t argument;
	uint64_t size;
};

static int fail(const char* message)
{
	fprintf(stderr, "FAIL: %s\n", message);
	return 1;
}

int main(void)
{
	/* YM_TRACE_FILE must be set before the first allocation. */
	int file_descriptor = mkstemp(trace_path);
	close(file_descriptor);
	setenv("YM_TRACE_FILE", trace_path, 1);

	void* first = ym_malloc(100);
	void* second = ym_realloc(first, 5000);
	void* third = ym_calloc(10, 10);
	void* fourth = NULL;
	int aligned_result = ym_posix_memalign(&fourth, 64, 100);
	if (first == NULL || second == NULL || third == NULL || fourth == NULL || aligned_result != 0)
		return fail("allocation failed");

	pthread_t thread;
	pthread_create(&thread, NULL, second_thread_main, NULL);
	pthread_join(thread, NULL);

	ym_free(second);
	ym_free(third);
	ym_free(fourth);
	ym_trace_flush_all();

	struct expected_record_s expected[7];
	expected[0] = (struct expected_record_s){ YM_TRACE_MALLOC, (uint64_t)(uintptr_t)first, 0, 100 };
	expected[1] = (struct expected_record_s){ YM_TRACE_REALLOC, (uint64_t)(uintptr_t)second, (uint64_t)(uintptr_t)first, 5000 };
	expected[2] = (struct expected_record_s){ YM_TRACE_CALLOC, (uint64_t)(uintptr_t)third, 0, 100 };
	expected[3] = (struct expected_record_s){ YM_TRACE_ALIGNED, (uint64_t)(uintptr_t)fourth, 64, 100 };
	expected[4] = (struct expected_record_s){ YM_TRACE_FREE, (uint64_t)(uintptr_t)second, 0, 0 };
	expected[5] = (struct expected_record_s){ YM_TRACE_FREE, (uint64_t)(uintptr_t)third, 0, 0 };
	expected[6] = (struct expected_record_s){ YM_TRACE_FREE, (uint64_t)(uintptr_t)fourth, 0, 0 };

	FILE* file = fopen(trace_path, "rb");
	if (file == NULL)
		return fail("cannot open the trace file");

	ym_trace_header_t header;
	if (fread(&header, sizeof(header), 1, file) != 1)
		return fail("cannot read the trace header");
	if (memcmp(header.magic, YM_TRACE_MAGIC, 8) != 0)
		return fail("bad trace magic");
	if (header.record_size != sizeof(ym_trace_record_t))
		return fail("bad trace record_size");

	size_t thread_one_count = 0;
	int thread_two_malloc = 0;
	int thread_two_free = 0;
	ym_trace_record_t record;
	while (fread(&record, sizeof(record), 1, file) == 1)
	{
		if (record.thread == 1)
		{
			if (thread_one_count >= 7)
				return fail("more than 7 records for the main thread");
			if (record.operation != expected[thread_one_count].operation)
				return fail("wrong operation for the main thread");
			if (record.pointer != expected[thread_one_count].pointer)
				return fail("wrong pointer for the main thread");
			if (record.argument != expected[thread_one_count].argument)
				return fail("wrong argument for the main thread");
			if (record.size != expected[thread_one_count].size)
				return fail("wrong size for the main thread");
			thread_one_count++;
		}
		else if (record.thread == 2)
		{
			if (record.operation == YM_TRACE_MALLOC)
				thread_two_malloc = 1;
			if (record.operation == YM_TRACE_FREE)
				thread_two_free = 1;
		}
	}
	fclose(file);

	if (thread_one_count != 7)
		return fail("the main thread did not produce exactly 7 records");
	if (!thread_two_malloc || !thread_two_free)
		return fail("the second thread's malloc or free is missing");

	unlink(trace_path);
	printf("OK\n");
	return 0;
}