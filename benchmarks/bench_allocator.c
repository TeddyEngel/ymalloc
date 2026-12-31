#include "bench_allocator.h"

#include "ymalloc.h"

#include <stdlib.h>
#include <string.h>

static void* ym_bench_system_allocate(size_t size)
{
	return malloc(size);
}

static void ym_bench_system_release(void* pointer)
{
	free(pointer);
}

static void* ym_bench_system_reallocate(void* pointer, size_t size)
{
	return realloc(pointer, size);
}

static const ym_bench_allocator_t ym_bench_system_allocator =
{
	"system",
	ym_bench_system_allocate,
	ym_bench_system_release,
	ym_bench_system_reallocate
};

static void* ym_bench_ymalloc_allocate(size_t size)
{
	return ym_malloc(size);
}

static void ym_bench_ymalloc_release(void* pointer)
{
	ym_free(pointer);
}

/* Not implemented until session 2. */
static void* ym_bench_ymalloc_reallocate(void* pointer, size_t size)
{
	(void)pointer;
	(void)size;
	return NULL;
}

static const ym_bench_allocator_t ym_bench_ymalloc_allocator =
{
	"ymalloc",
	ym_bench_ymalloc_allocate,
	ym_bench_ymalloc_release,
	ym_bench_ymalloc_reallocate
};

/* Static table so new allocators (mimalloc) are one line later. */
static const ym_bench_allocator_t* const ym_bench_allocator_table[] =
{
	&ym_bench_system_allocator,
	&ym_bench_ymalloc_allocator
};

#define YM_BENCH_ALLOCATOR_TABLE_COUNT \
	(sizeof(ym_bench_allocator_table) / sizeof(ym_bench_allocator_table[0]))

const ym_bench_allocator_t* ym_bench_find_allocator(const char* name)
{
	if (name == NULL)
		return NULL;

	for (size_t index = 0; index < YM_BENCH_ALLOCATOR_TABLE_COUNT; index++)
	{
		if (strcmp(ym_bench_allocator_table[index]->name, name) == 0)
			return ym_bench_allocator_table[index];
	}

	return NULL;
}

size_t ym_bench_allocator_count(void)
{
	return YM_BENCH_ALLOCATOR_TABLE_COUNT;
}

const ym_bench_allocator_t* ym_bench_allocator_at(size_t index)
{
	if (index >= YM_BENCH_ALLOCATOR_TABLE_COUNT)
		return NULL;

	return ym_bench_allocator_table[index];
}