#include "ymalloc.h"

#include <assert.h>

#include "heap.h"
#include "large.h"
#include "segment.h"
#include "size_class.h"
#include "ym_common.h"
#include "ym_slab.h"

/* Slow path shared by every size that misses the direct fast path: binds a
 * heap when the thread has none, then takes the block from the active slab
 * or falls into the malloc slow path (section 5.3). */
static YM_NOINLINE void* malloc_generic(ym_heap_t* heap, size_t size)
{
	if (size > YM_MEDIUM_SIZE_MAXIMUM)
		return ym_large_allocate(size);
	if (heap == &ym_empty_heap)
	{
		heap = ym_heap_bind();
		if (heap == NULL)
			return NULL;
	}
	unsigned class_index = ym_size_class_of(size);
	if (size > YM_DIRECT_SIZE_MAXIMUM)
	{
		ym_slab_t* slab = heap->queues[class_index].active;
		if (slab != NULL && slab->free != NULL)
			return ym_slab_pop(slab);
	}
	return ym_heap_allocate_slow(heap, class_index);
}

YM_HOT void* ym_malloc(size_t size)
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

YM_HOT void ym_free(void* pointer)
{
	if (pointer == NULL)
		return;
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

void ym_thread_flush(void)
{
	ym_heap_t* heap = ym_heap_thread();
	if (heap != &ym_empty_heap)
		ym_heap_flush_remote(heap);
}