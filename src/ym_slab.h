#ifndef YM_YM_SLAB_H
#define YM_YM_SLAB_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "segment.h"

/* Owner-thread slab operations (docs/DESIGN.md sections 3.2, 3.3 and 6.4
 * step 3). Only the slab's owner thread calls anything declared here; the
 * remote free path (section 6) lands in a later task. */

typedef void (*ym_constructor_t)(void* object, size_t size);

/* Initialises freshly taken slab metadata (already zeroed by
 * ym_segment_take_slab). start = ym_segment_slab_start(segment, index);
 * object_size = footprint incl. link padding (>= 8, multiple of 8);
 * reserved = YM_SLAB_SIZE / object_size; capacity 0; free/local_free NULL;
 * used 0; remote_free stored as 0 (relaxed); owner stored LAST with
 * ym_atomic_store_release. */
void ym_slab_initialize(ym_slab_t* slab, ym_segment_t* segment, struct ym_heap_s* owner,
	uint32_t object_size, uint32_t link_offset, uint16_t class_index, uint8_t strategy);

/* Block link helpers honouring slab->link_offset (section 3.3). Owner thread only. */
YM_INLINE ym_block_t* ym_block_next(const ym_slab_t* slab, const ym_block_t* block)
{
	assert(slab != NULL);
	assert(block != NULL);
	return *(ym_block_t* const*)((const char*)block + slab->link_offset);
}

YM_INLINE void ym_block_set_next(const ym_slab_t* slab, ym_block_t* block, ym_block_t* next)
{
	assert(slab != NULL);
	assert(block != NULL);
	*(ym_block_t**)((char*)block + slab->link_offset) = next;
}

/* Carves fresh blocks from the bump region into slab->free (which must be
 * NULL). Carves min(reserved - capacity, maximum(1, page_size / object_size))
 * blocks, where page_size = ym_os_page_size(), so memory is touched one OS
 * page at a time. Blocks are linked in increasing address order (first carved
 * = head). If constructor != NULL it is called on each carved block with
 * constructor_size. Returns the number carved (0 if the slab is fully
 * carved). Owner thread only. */
uint32_t ym_slab_carve(ym_slab_t* slab, ym_constructor_t constructor, size_t constructor_size);

/* Pops one block (honours link_offset). Returns NULL if slab->free is empty.
 * Increments used. Owner thread only. */
void* ym_slab_pop(ym_slab_t* slab);

/* Owner free: pushes onto local_free (honours link_offset), decrements used.
 * Owner thread only. */
void ym_slab_push_local(ym_slab_t* slab, void* object);

/* DESIGN 6.4 step 3 only: if free == NULL, move local_free to free. Returns 1
 * if free is non-empty afterwards. Owner thread only. */
int ym_slab_collect_local(ym_slab_t* slab);

/* Makes free non-empty if at all possible without remote frees:
 * collect_local, else carve (constructor passed through). Returns 1 if free
 * is non-empty afterwards. Owner thread only. */
int ym_slab_refill(ym_slab_t* slab, ym_constructor_t constructor, size_t constructor_size);

YM_INLINE int ym_slab_is_unused(const ym_slab_t* slab)
{
	assert(slab != NULL);
	return slab->used == 0;
}

YM_INLINE int ym_slab_is_fully_carved(const ym_slab_t* slab)
{
	assert(slab != NULL);
	return slab->capacity == slab->reserved;
}

#endif