#include "unity/unity.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "trace.h"

/* Trace recorder unit tests (docs/DESIGN.md 13.1 and 13.2). They drive a
 * ym_trace_buffer_t directly against a temporary file; no YM_TRACE build
 * needed. */

static int read_whole_file(const char* path, void** data)
{
	int file_descriptor = open(path, O_RDONLY);
	if (file_descriptor < 0)
		return -1;

	off_t size = lseek(file_descriptor, 0, SEEK_END);
	if (size < 0)
	{
		close(file_descriptor);
		return -1;
	}
	if (lseek(file_descriptor, 0, SEEK_SET) < 0)
	{
		close(file_descriptor);
		return -1;
	}

	char* bytes = malloc((size_t)size);
	if (bytes == NULL)
	{
		close(file_descriptor);
		return -1;
	}

	off_t read_bytes = 0;
	while (read_bytes < size)
	{
		ssize_t chunk = read(file_descriptor, bytes + read_bytes, (size_t)(size - read_bytes));
		if (chunk <= 0)
		{
			free(bytes);
			close(file_descriptor);
			return -1;
		}
		read_bytes += chunk;
	}

	close(file_descriptor);
	*data = bytes;
	return (int)size;
}

static void test_TraceBufferAppend_ThreeRecords_FlushWritesHeaderAndRecords(void)
{
	// Arrange
	char path[] = "/tmp/ymalloc_trace_unit_XXXXXX";
	int file_descriptor = mkstemp(path);
	TEST_ASSERT_GREATER_OR_EQUAL(0, file_descriptor);

	ym_trace_record_t records[3];
	memset(records, 0, sizeof(records));
	ym_trace_buffer_t buffer;
	buffer.records = records;
	buffer.count = 0;
	buffer.capacity = 3;
	buffer.thread = 0;

	// Act
	ym_trace_buffer_append(&buffer, file_descriptor, YM_TRACE_MALLOC, 0x1000, 0, 64);
	ym_trace_buffer_append(&buffer, file_descriptor, YM_TRACE_FREE, 0x1000, 0, 0);
	ym_trace_buffer_append(&buffer, file_descriptor, YM_TRACE_CALLOC, 0x2000, 0, 100);
	ym_trace_buffer_flush(&buffer, file_descriptor);

	uint32_t thread_number = buffer.thread;
	close(file_descriptor);

	void* file_data;
	int file_size = read_whole_file(path, &file_data);
	char* bytes = file_data;

	// Assert
	TEST_ASSERT_EQUAL_INT((int)(sizeof(ym_trace_header_t) + 3 * sizeof(ym_trace_record_t)), file_size);
	TEST_ASSERT_NOT_EQUAL(0u, thread_number);

	ym_trace_header_t header;
	memcpy(&header, bytes, sizeof(header));
	TEST_ASSERT_EQUAL_MEMORY(YM_TRACE_MAGIC, header.magic, 8);
	TEST_ASSERT_EQUAL_UINT32(40, header.record_size);
	TEST_ASSERT_EQUAL_UINT32(0, header.reserved);

	const uint64_t expected_pointers[3] = { 0x1000, 0x1000, 0x2000 };
	const uint64_t expected_sizes[3] = { 64, 0, 100 };
	const uint8_t expected_operations[3] = { YM_TRACE_MALLOC, YM_TRACE_FREE, YM_TRACE_CALLOC };
	uint64_t previous_timestamp = 0;
	for (uint32_t index = 0; index < 3; index++)
	{
		ym_trace_record_t record;
		memcpy(&record, bytes + sizeof(ym_trace_header_t) + index * sizeof(ym_trace_record_t), sizeof(record));
		TEST_ASSERT_EQUAL_UINT64(expected_pointers[index], record.pointer);
		TEST_ASSERT_EQUAL_UINT64(expected_sizes[index], record.size);
		TEST_ASSERT_EQUAL_UINT8(expected_operations[index], record.operation);
		TEST_ASSERT_EQUAL_UINT32(thread_number, record.thread);
		TEST_ASSERT_GREATER_OR_EQUAL_UINT64(previous_timestamp, record.timestamp);
		previous_timestamp = record.timestamp;
	}

	free(bytes);
	unlink(path);
}

static void test_TraceBufferAppend_MoreThanCapacity_FlushesAutomatically(void)
{
	// Arrange
	char path[] = "/tmp/ymalloc_trace_unit_XXXXXX";
	int file_descriptor = mkstemp(path);
	TEST_ASSERT_GREATER_OR_EQUAL(0, file_descriptor);

	ym_trace_record_t records[4];
	memset(records, 0, sizeof(records));
	ym_trace_buffer_t buffer;
	buffer.records = records;
	buffer.count = 0;
	buffer.capacity = 4;
	buffer.thread = 0;

	// Act
	for (uint32_t index = 0; index < 10; index++)
		ym_trace_buffer_append(&buffer, file_descriptor, YM_TRACE_MALLOC, (uint64_t)index + 1, 0, index + 1);
	ym_trace_buffer_flush(&buffer, file_descriptor);
	close(file_descriptor);

	void* file_data;
	int file_size = read_whole_file(path, &file_data);
	char* bytes = file_data;

	// Assert
	TEST_ASSERT_NOT_EQUAL(0u, buffer.thread);
	TEST_ASSERT_EQUAL_UINT32(0, buffer.count);
	TEST_ASSERT_EQUAL_INT((int)(sizeof(ym_trace_header_t) + 10 * sizeof(ym_trace_record_t)), file_size);

	ym_trace_header_t header;
	memcpy(&header, bytes, sizeof(header));
	TEST_ASSERT_EQUAL_MEMORY(YM_TRACE_MAGIC, header.magic, 8);

	for (uint32_t index = 0; index < 10; index++)
	{
		ym_trace_record_t record;
		memcpy(&record, bytes + sizeof(ym_trace_header_t) + index * sizeof(ym_trace_record_t), sizeof(record));
		TEST_ASSERT_EQUAL_UINT64(index + 1, record.pointer);
		TEST_ASSERT_EQUAL_UINT64(index + 1, record.size);
		TEST_ASSERT_EQUAL_UINT32(buffer.thread, record.thread);
	}

	free(bytes);
	unlink(path);
}

void run_trace_tests(void)
{
	RUN_TEST(test_TraceBufferAppend_ThreeRecords_FlushWritesHeaderAndRecords);
	RUN_TEST(test_TraceBufferAppend_MoreThanCapacity_FlushesAutomatically);
}