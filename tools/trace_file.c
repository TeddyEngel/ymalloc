#include "trace_file.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int ym_trace_load(const char* path, ym_trace_t* trace)
{
	trace->records = NULL;
	trace->count = 0;

	FILE* file = fopen(path, "rb");
	if (file == NULL)
		return -1;

	ym_trace_header_t header;
	if (fread(&header, sizeof(header), 1, file) != 1)
	{
		fclose(file);
		return -1;
	}
	if (memcmp(header.magic, YM_TRACE_MAGIC, 8) != 0 ||
		header.record_size != (uint32_t)sizeof(ym_trace_record_t))
	{
		fclose(file);
		return -1;
	}

	if (fseek(file, 0, SEEK_END) != 0)
	{
		fclose(file);
		return -1;
	}
	long file_size = ftell(file);
	if (file_size < 0 || (size_t)file_size < sizeof(ym_trace_header_t))
	{
		fclose(file);
		return -1;
	}
	if (fseek(file, (long)sizeof(ym_trace_header_t), SEEK_SET) != 0)
	{
		fclose(file);
		return -1;
	}

	size_t record_bytes = (size_t)file_size - sizeof(ym_trace_header_t);
	size_t count = record_bytes / sizeof(ym_trace_record_t);

	ym_trace_record_t* records = NULL;
	if (count > 0)
	{
		records = malloc(count * sizeof(ym_trace_record_t));
		if (records == NULL)
		{
			fclose(file);
			return -1;
		}
		if (fread(records, sizeof(ym_trace_record_t), count, file) != count)
		{
			free(records);
			fclose(file);
			return -1;
		}
	}

	fclose(file);
	trace->records = records;
	trace->count = count;
	return 0;
}

int ym_trace_write(const char* path, const ym_trace_record_t* records, size_t count)
{
	FILE* file = fopen(path, "wb");
	if (file == NULL)
		return -1;

	ym_trace_header_t header;
	memcpy(header.magic, YM_TRACE_MAGIC, 8);
	header.record_size = (uint32_t)sizeof(ym_trace_record_t);
	header.reserved = 0;

	int result = 0;
	if (fwrite(&header, sizeof(header), 1, file) != 1)
		result = -1;
	else if (count > 0 && fwrite(records, sizeof(ym_trace_record_t), count, file) != count)
		result = -1;

	if (fclose(file) != 0)
		result = -1;
	return result;
}

static void ym_trace_merge_sort(ym_trace_record_t* records, size_t count, ym_trace_record_t* scratch)
{
	if (count < 2)
		return;

	size_t middle = count / 2;
	ym_trace_merge_sort(records, middle, scratch);
	ym_trace_merge_sort(records + middle, count - middle, scratch);

	size_t left = 0;
	size_t right = middle;
	size_t scratch_index = 0;
	while (left < middle && right < count)
	{
		/* <= keeps the sort stable: equal timestamps keep file order */
		if (records[left].timestamp <= records[right].timestamp)
			scratch[scratch_index++] = records[left++];
		else
			scratch[scratch_index++] = records[right++];
	}
	while (left < middle)
		scratch[scratch_index++] = records[left++];
	while (right < count)
		scratch[scratch_index++] = records[right++];

	memcpy(records, scratch, count * sizeof(ym_trace_record_t));
}

void ym_trace_sort_by_timestamp(ym_trace_t* trace)
{
	if (trace->count < 2)
		return;

	ym_trace_record_t* scratch = malloc(trace->count * sizeof(ym_trace_record_t));
	if (scratch == NULL)
		return;

	ym_trace_merge_sort(trace->records, trace->count, scratch);
	free(scratch);
}

void ym_trace_destroy(ym_trace_t* trace)
{
	free(trace->records);
	trace->records = NULL;
	trace->count = 0;
}