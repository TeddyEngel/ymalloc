#ifndef YM_BENCH_ALLOCATOR_H
#define YM_BENCH_ALLOCATOR_H

#include <stddef.h>

typedef struct ym_bench_allocator_s
{
	const char* name;
	void* (*allocate)(size_t size);
	void (*release)(void* pointer);
	void* (*reallocate)(void* pointer, size_t size);
} ym_bench_allocator_t;

/* Returns the allocator with that name or NULL. Known now: "system"
 * (malloc/free/realloc). */
const ym_bench_allocator_t* ym_bench_find_allocator(const char* name);

/* Number of registered allocators and access by index, for
 * "--allocator=all". ym_bench_allocator_at returns NULL for an index
 * outside [0, count). */
size_t ym_bench_allocator_count(void);
const ym_bench_allocator_t* ym_bench_allocator_at(size_t index);

#endif /* YM_BENCH_ALLOCATOR_H */