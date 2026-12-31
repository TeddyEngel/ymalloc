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

/* Remote free path (docs/DESIGN.md sections 6.1 and 6.3). Any thread may
 * call ym_slab_remote_push; the rest are owner-thread only unless noted. */

/* Pushes the chain first..last (count blocks, already linked through
 * link_offset; last's link is overwritten) onto slab->remote_free with one
 * CAS loop (6.1). Returns 1 when the caller must notify the owner (the state
 * was WATCH, now BUSY), else 0. count is used only by the asserts. */
int ym_slab_remote_push(ym_slab_t* slab, ym_block_t* first, ym_block_t* last, uint32_t count);

/* Any thread, only after ym_slab_remote_push returned 1 and the slab was
 * pushed onto the owner's notified list: CAS loop changing the state bits
 * from BUSY to NONE while keeping the pointer bits (6.3 step 3). */
void ym_slab_finish_notify(ym_slab_t* slab);

/* Owner only (6.4 steps 1-2): takes the whole remote_free chain with a CAS,
 * appends it to local_free, subtracts the block count from used and returns
 * the count. The state bits are kept. */
uint32_t ym_slab_collect_remote(ym_slab_t* slab);

/* Owner only: full collect, ym_slab_collect_remote then
 * ym_slab_collect_local. Returns 1 if free is non-empty afterwards. */
int ym_slab_collect(ym_slab_t* slab);

/* Owner only: moves the slab to its full list by CASing remote_free from
 * exactly YM_NOTIFY_NONE (no pointer, state NONE) to YM_NOTIFY_WATCH (6.3).
 * Returns 1 on success, 0 when blocks are pending or the state is not NONE. */
int ym_slab_try_watch(ym_slab_t* slab);

/* Owner only: when the state is WATCH, CAS it to NONE keeping the pointer
 * bits; BUSY and NONE are left alone (6.3). */
void ym_slab_unwatch(ym_slab_t* slab);

/* Any thread: the current notify state bits of remote_free (6.3). */
uintptr_t ym_slab_notify_state(const ym_slab_t* slab);

#endif