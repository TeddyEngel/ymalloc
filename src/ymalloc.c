#include "ymalloc.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "heap.h"
#include "large.h"
#include "platform/os.h"
#include "segment.h"
#include "size_class.h"
#include "trace.h"
#include "ym_common.h"
#include "ym_slab.h"

/* Slow path shared by every size that misses the direct fast path: binds a
 * heap when the thread has none, then takes the block from the active slab
 * or falls into the malloc slow path (section 5.3). */
static YM_NOINLINE void* malloc_generic(ym_heap_t* heap, size_t size)
{
	if (size > YM_MEDIUM_SIZE_MAXIMUM)
	{
		void* region = ym_large_allocate(size);
		if (region == NULL)
		{
			errno = ENOMEM;
			return NULL;
		}
		return region;
	}
	if (heap == &ym_empty_heap)
	{
		heap = ym_heap_bind();
		if (heap == NULL)
		{
			errno = ENOMEM;
			return NULL;
		}
	}
	unsigned class_index = ym_size_class_of(size);
	if (size > YM_DIRECT_SIZE_MAXIMUM)
	{
		ym_slab_t* slab = heap->queues[class_index].active;
		if (slab != NULL && slab->free != NULL)
			return ym_slab_pop(slab);
	}
	void* block = ym_heap_allocate_slow(heap, class_index);
	if (block == NULL)
		errno = ENOMEM;
	return block;
}

/* Untraced malloc body: every internal caller (calloc, realloc, aligned
 * allocation) uses it so each public call records exactly one event. */
static YM_HOT void* malloc_body(size_t size)
{
	ym_heap_t* heap = ym_heap_thread();
	if (YM_LIKELY(size <= YM_DIRECT_SIZE_MAXIMUM))
	{
		ym_slab_t* slab = heap->direct[(size + 7) >> 3];
		ym_block_t* block = slab->free;
		if (YM_LIKELY(block != NULL))
		{
			slab->free = block->next;
			slab->used++;
			return block;
		}
	}
	return malloc_generic(heap, size);
}

YM_HOT void* ym_malloc(size_t size)
{
	void* pointer = malloc_body(size);
#if YM_TRACE
	ym_trace_record(YM_TRACE_MALLOC, (uint64_t)(uintptr_t)pointer, 0, size);
#endif
	return pointer;
}

/* Untraced free body; see malloc_body. */
static void free_body(void* pointer)
{
	ym_segment_t* segment = ym_segment_of(pointer);
	ym_slab_t* slab = ym_slab_of(segment, pointer);
	ym_heap_t* heap = ym_heap_thread();
	/* relaxed: owner is written once with a release store before any pointer into the slab escapes (DESIGN 5.2) */
	if (YM_LIKELY(ym_atomic_load_relaxed(&slab->owner) == heap))
	{
		assert(slab->link_offset == 0);
		assert(slab->used > 0); /* catches double frees in debug builds */
		ym_block_t* block = pointer;
		block->next = slab->local_free;
		slab->local_free = block;
		if (YM_UNLIKELY(--slab->used == 0) || YM_UNLIKELY(slab->in_full))
			ym_heap_free_local_slow(heap, slab);
		return;
	}
	ym_heap_free_remote(heap, slab, pointer);
}

YM_HOT void ym_free(void* pointer)
{
	if (pointer == NULL)
		return;
#if YM_TRACE
	/* Recorded before the block is freed: pointer is the freed
	 * pointer, argument and size are 0 (docs/DESIGN.md 13.1). */
	ym_trace_record(YM_TRACE_FREE, (uint64_t)(uintptr_t)pointer, 0, 0);
#endif
	free_body(pointer);
}

size_t ym_usable_size(const void* pointer)
{
	if (pointer == NULL)
		return 0;
	ym_segment_t* segment = ym_segment_of(pointer);
	ym_slab_t* slab = ym_slab_of(segment, pointer);
	if (slab->strategy == YM_KIND_LARGE)
		return ym_large_usable_size(segment);
	return slab->object_size;
}

void* ym_calloc(size_t count, size_t size)
{
	size_t total;
	if (__builtin_mul_overflow(count, size, &total))
	{
		errno = ENOMEM;
		return NULL;
	}
	void* pointer;
	if (total > YM_MEDIUM_SIZE_MAXIMUM)
		pointer = ym_large_allocate_zeroed(total);
	else
	{
		pointer = malloc_body(total);
		if (pointer != NULL)
			memset(pointer, 0, total);
	}
#if YM_TRACE
	ym_trace_record(YM_TRACE_CALLOC, (uint64_t)(uintptr_t)pointer, 0, total);
#endif
	return pointer;
}

void ym_thread_flush(void)
{
	ym_heap_t* heap = ym_heap_thread();
	if (heap != &ym_empty_heap)
		ym_heap_flush_remote(heap);
}

/* Forces memory return on the calling thread's heap (docs/DESIGN.md 14.2):
 * flushes the remote free cache, then purges the retired spans, decommitting
 * dirty slabs and releasing the fully free segments beyond the segment
 * cache. A no-op when the thread has no heap. The large region cache purge
 * (14.3) is added in a later session. */
void ym_collect(void)
{
	ym_heap_t* heap = ym_heap_thread();
	if (heap == &ym_empty_heap)
		return;
	ym_heap_flush_remote(heap);
	ym_heap_purge(heap, ym_os_now_coarse_nanoseconds(), 1);
	ym_large_cache_purge();
}
/* A block that grows past the small classes is probably a growing buffer, so
 * it moves to a large region with virtual headroom and later growth is in
 * place; costs at least two pages per such block. */
#define YM_REALLOC_HEADROOM_THRESHOLD YM_SMALL_SIZE_MAXIMUM

static void* realloc_body(void* pointer, size_t size)
{
	if (pointer == NULL)
		return malloc_body(size);
	if (size == 0)
	{
		free_body(pointer);
		return malloc_body(0);
	}
	ym_segment_t* segment = ym_segment_of(pointer);
	ym_slab_t* slab = ym_slab_of(segment, pointer);
	if (slab->strategy == YM_KIND_LARGE)
		return ym_large_reallocate(pointer, size);
	size_t usable = ym_usable_size(pointer);
	if (size <= usable && size >= usable / 2)
		return pointer;
	if (size > usable && size > YM_REALLOC_HEADROOM_THRESHOLD)
	{
		void* headroom_pointer = ym_large_allocate_with_headroom(size);
		if (headroom_pointer == NULL)
		{
			errno = ENOMEM;
			return NULL;
		}
		memcpy(headroom_pointer, pointer, (usable < size) ? usable : size);
		free_body(pointer);
		return headroom_pointer;
	}
	void* new_pointer = malloc_body(size);
	if (new_pointer == NULL)
	{
		errno = ENOMEM;
		return NULL;
	}
	memcpy(new_pointer, pointer, (usable < size) ? usable : size);
	free_body(pointer);
	return new_pointer;
}

void* ym_realloc(void* pointer, size_t size)
{
	void* result = realloc_body(pointer, size);
#if YM_TRACE
	/* One event per public call: pointer is the result, argument the old
	 * pointer (docs/DESIGN.md 13.1). */
	ym_trace_record(YM_TRACE_REALLOC, (uint64_t)(uintptr_t)result, (uint64_t)(uintptr_t)pointer, size);
#endif
	return result;
}

/* True when alignment is a power of two; 0 is not. */
static int alignment_is_power_of_two(size_t alignment)
{
	return alignment != 0 && (alignment & (alignment - 1)) == 0;
}

/* Shared body of the four aligned entry points (docs/DESIGN.md 12.4). The
 * caller has validated alignment; size may be 0. Returns NULL when the
 * alignment is at or above the segment size or the OS refuses memory. */
static YM_NOINLINE void* aligned_allocate(size_t alignment, size_t size)
{
	size_t minimum = (size > alignment) ? size : alignment;

	if (alignment <= 16)
	{
		/* Every block is 8-byte aligned and every class of 16 bytes or more
		 * is a multiple of 16, so allocating max(size, alignment) bytes gives
		 * an alignment of at most 16; class 8 alone is only 8-aligned. */
		return malloc_body(minimum);
	}

	if (alignment <= 65536 && minimum <= YM_MEDIUM_SIZE_MAXIMUM)
	{
		/* Spans start on 64 KiB boundaries and objects sit at multiples of
		 * the class size, so the first class whose size is a multiple of
		 * alignment aligns every object of that class. */
		unsigned class_index = ym_size_class_of(minimum);
		for (; class_index < YM_SIZE_CLASS_COUNT; class_index++)
		{
			size_t class_size = ym_size_class_size(class_index);
			if (class_size % alignment == 0)
				return malloc_body(class_size);
		}
		/* Unreachable: 262144 is a multiple of every power-of-two alignment
		 * up to 64 KiB, so the walk always ends by the last class. */
	}

	if (alignment >= YM_SEGMENT_SIZE)
		return NULL;
	return ym_large_allocate_aligned(size, alignment);
}

int ym_posix_memalign(void** result, size_t alignment, size_t size)
{
	if (result == NULL)
		return EINVAL;
	if (!alignment_is_power_of_two(alignment) || alignment % sizeof(void*) != 0)
		return EINVAL;
	void* pointer = aligned_allocate(alignment, size);
	if (pointer == NULL)
		return ENOMEM;
	*result = pointer;
#if YM_TRACE
	ym_trace_record(YM_TRACE_ALIGNED, (uint64_t)(uintptr_t)pointer, alignment, size);
#endif
	return 0;
}

void* ym_aligned_alloc(size_t alignment, size_t size)
{
	if (!alignment_is_power_of_two(alignment))
	{
		errno = EINVAL;
		return NULL;
	}
	void* pointer = aligned_allocate(alignment, size);
	if (pointer == NULL)
		errno = ENOMEM;
#if YM_TRACE
	if (pointer != NULL)
		ym_trace_record(YM_TRACE_ALIGNED, (uint64_t)(uintptr_t)pointer, alignment, size);
#endif
	return pointer;
}

void* ym_memalign(size_t alignment, size_t size)
{
	if (alignment < sizeof(void*))
		alignment = sizeof(void*);
	if (!alignment_is_power_of_two(alignment))
	{
		errno = EINVAL;
		return NULL;
	}
	void* pointer = aligned_allocate(alignment, size);
	if (pointer == NULL)
		errno = ENOMEM;
#if YM_TRACE
	if (pointer != NULL)
		ym_trace_record(YM_TRACE_ALIGNED, (uint64_t)(uintptr_t)pointer, alignment, size);
#endif
	return pointer;
}

void* ym_valloc(size_t size)
{
	return ym_memalign(ym_os_page_size(), size);
}
