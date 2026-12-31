#include "unity/unity.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "trace_file.h"

/* Trace file loader and writer unit tests (docs/DESIGN.md 13.1). */

#define TRACE_FILE_TEST_PATH "/tmp/ymalloc_test_trace_file.trace"

static void test_TraceWrite_ThenLoad_ReturnsSameRecords(void)
{
	// Arrange
	ym_trace_record_t records[3];
	memset(records, 0, sizeof(records));
	records[0].timestamp = 10;
	records[0].pointer = 0x1000;
	records[0].size = 64;
	records[0].thread = 1;
	records[0].operation = YM_TRACE_MALLOC;
	records[1].timestamp = 20;
	records[1].pointer = 0x2000;
	records[1].size = 0;
	records[1].thread = 1;
	records[1].operation = YM_TRACE_FREE;
	records[2].timestamp = 30;
	records[2].pointer = 0x3000;
	records[2].size = 100;
	records[2].thread = 2;
	records[2].operation = YM_TRACE_CALLOC;

	// Act
	int write_result = ym_trace_write(TRACE_FILE_TEST_PATH, records, 3);
	ym_trace_t trace;
	int load_result = ym_trace_load(TRACE_FILE_TEST_PATH, &trace);

	// Assert
	TEST_ASSERT_EQUAL_INT(0, write_result);
	TEST_ASSERT_EQUAL_INT(0, load_result);
	TEST_ASSERT_TRUE(trace.count == 3);
	for (uint32_t index = 0; index < 3; index++)
	{
		TEST_ASSERT_TRUE(records[index].timestamp == trace.records[index].timestamp);
		TEST_ASSERT_TRUE(records[index].pointer == trace.records[index].pointer);
		TEST_ASSERT_TRUE(records[index].size == trace.records[index].size);
		TEST_ASSERT_TRUE(records[index].thread == trace.records[index].thread);
		TEST_ASSERT_TRUE(records[index].operation == trace.records[index].operation);
	}

	ym_trace_destroy(&trace);
	unlink(TRACE_FILE_TEST_PATH);
}

static void test_TraceLoad_BadMagic_ReturnsMinusOne(void)
{
	// Arrange
	FILE* file = fopen(TRACE_FILE_TEST_PATH, "wb");
	TEST_ASSERT_NOT_NULL(file);
	ym_trace_header_t header;
	memcpy(header.magic, "BADMAGIC", 8);
	header.record_size = (uint32_t)sizeof(ym_trace_record_t);
	header.reserved = 0;
	TEST_ASSERT_EQUAL_UINT64(1, (uint64_t)fwrite(&header, sizeof(header), 1, file));
	fclose(file);

	// Act
	ym_trace_t trace;
	int result = ym_trace_load(TRACE_FILE_TEST_PATH, &trace);

	// Assert
	TEST_ASSERT_EQUAL_INT(-1, result);
	unlink(TRACE_FILE_TEST_PATH);
}

static void test_TraceLoad_MissingFile_ReturnsMinusOne(void)
{
	// Arrange
	unlink(TRACE_FILE_TEST_PATH);

	// Act
	ym_trace_t trace;
	int result = ym_trace_load(TRACE_FILE_TEST_PATH, &trace);

	// Assert
	TEST_ASSERT_EQUAL_INT(-1, result);
}

static void test_TraceSortByTimestamp_EqualTimestamps_KeepFileOrder(void)
{
	// Arrange
	static const uint64_t timestamps[5] = { 5, 1, 5, 1, 9 };
	ym_trace_record_t* records = malloc(5 * sizeof(ym_trace_record_t));
	TEST_ASSERT_NOT_NULL(records);
	for (uint32_t index = 0; index < 5; index++)
	{
		records[index].timestamp = timestamps[index];
		records[index].pointer = index;
	}
	ym_trace_t trace;
	trace.records = records;
	trace.count = 5;

	// Act
	ym_trace_sort_by_timestamp(&trace);

	// Assert
	static const uint64_t expected_pointers[5] = { 1, 3, 0, 2, 4 };
	for (uint32_t index = 0; index < 5; index++)
		TEST_ASSERT_TRUE(trace.records[index].pointer == expected_pointers[index]);

	ym_trace_destroy(&trace);
}

void run_trace_file_tests(void)
{
	RUN_TEST(test_TraceWrite_ThenLoad_ReturnsSameRecords);
	RUN_TEST(test_TraceLoad_BadMagic_ReturnsMinusOne);
	RUN_TEST(test_TraceLoad_MissingFile_ReturnsMinusOne);
	RUN_TEST(test_TraceSortByTimestamp_EqualTimestamps_KeepFileOrder);
}