#include "ym_slab.h"

#include <assert.h>

#include "platform/os.h"

/* Owner-thread slab operations (docs/DESIGN.md sections 3.2, 3.3 and 6.4
 * step 3).
 *
 * Only the slab's owner thread calls anything in this file. The remote free
 * path (section 6) and the rest of the collect routine land in a later task. */

/* Initialises freshly taken slab metadata. The metadata struct is already
 * zeroed by ym_segment_take_slab; this fills in the class geometry and
 * publishes the owner last, with a release store, so any thread that reads
 * slab->owner after receiving a pointer into the slab sees it (5.2). */
void ym_slab_initialize(ym_slab_t* slab, ym_segment_t* segment, struct ym_heap_s* owner,
	uint32_t object_size, uint32_t link_offset, uint16_t class_index, uint8_t strategy)
{
	assert(slab != NULL);
	assert(segment != NULL);
	assert(owner != NULL);
	assert(object_size >= 8);
	assert((object_size % 8) == 0);
	assert(object_size <= YM_SLAB_SIZE);
	assert(link_offset + 8 <= object_size);
	assert(strategy <= YM_STRATEGY_C);

	size_t slab_index = ym_slab_index_of_metadata(slab);

	slab->start = ym_segment_slab_start(segment, slab_index);
	slab->object_size = object_size;
	slab->link_offset = link_offset;
	slab->class_index = class_index;
	slab->strategy = strategy;
	slab->reserved = (uint32_t)(YM_SLAB_SIZE / object_size);
	slab->capacity = 0;
	slab->free = NULL;
	slab->local_free = NULL;
	slab->used = 0;
	/* relaxed: no remote frees exist yet; the owner store below publishes the slab */
	ym_atomic_store_relaxed(&slab->remote_free, 0);
	/* release: pairs with the acquire loads in the free and notification paths
	 * (5.2 and 6.3); the owner goes last so no pointer escapes before it */
	ym_atomic_store_release(&slab->owner, owner);
}

/* Carves fresh blocks from the bump region into slab->free, one OS page of
 * memory at a time, so untouched pages never fault in early. Blocks are
 * linked in increasing address order with the first carved block as the head.
 * Returns the number of blocks carved, 0 when the slab is fully carved. */
uint32_t ym_slab_carve(ym_slab_t* slab, ym_constructor_t constructor, size_t constructor_size)
{
	assert(slab != NULL);
	assert(slab->free == NULL); /* carving is only legal while the free list is empty */
	assert(slab->capacity <= slab->reserved);

	uint32_t remaining = slab->reserved - slab->capacity;
	if (remaining == 0)
		return 0;

	size_t page_size = ym_os_page_size();
	size_t blocks_per_page = page_size / slab->object_size;
	if (blocks_per_page == 0)
		blocks_per_page = 1; /* object bigger than a page: still touch one page */

	uint32_t carved = (remaining < (uint32_t)blocks_per_page) ? remaining : (uint32_t)blocks_per_page;

	ym_block_t* block = (ym_block_t*)(slab->start + (size_t)slab->capacity * slab->object_size);
	ym_block_t* head = block;
	ym_block_t* previous = NULL;

	for (uint32_t index = 0; index < carved; index++)
	{
		if (constructor != NULL)
			constructor(block, constructor_size);

		if (previous != NULL)
			ym_block_set_next(slab, previous, block);

		ym_block_set_next(slab, block, NULL);
		previous = block;
		block = (ym_block_t*)((char*)block + slab->object_size);
	}

	slab->free = head;
	slab->capacity += carved;
	return carved;
}

/* Pops one block off the free list, honouring slab->link_offset. Returns NULL
 * when the free list is empty. Owner thread only. */
void* ym_slab_pop(ym_slab_t* slab)
{
	assert(slab != NULL);

	ym_block_t* block = slab->free;
	if (block == NULL)
		return NULL;

	slab->free = ym_block_next(slab, block);
	slab->used++;
	return block;
}

/* Owner free path: pushes the block onto local_free and decrements used. The
 * block is linked through link_offset so constructed state before the link
 * survives. Owner thread only. */
void ym_slab_push_local(ym_slab_t* slab, void* object)
{
	assert(slab != NULL);
	assert(object != NULL);
	assert(slab->used > 0);

	ym_block_t* block = (ym_block_t*)object;
	ym_block_set_next(slab, block, slab->local_free);
	slab->local_free = block;
	slab->used--;
}

/* DESIGN 6.4 step 3, owner only: when the free list is empty, move the whole
 * local_free chain onto it in O(1). When free is already non-empty, leave
 * local_free alone. Returns 1 when free is non-empty afterwards. */
int ym_slab_collect_local(ym_slab_t* slab)
{
	assert(slab != NULL);

	if (slab->free == NULL)
	{
		slab->free = slab->local_free;
		slab->local_free = NULL;
	}

	return (slab->free != NULL) ? 1 : 0;
}

/* Makes the free list non-empty if possible without any remote free: collect
 * local frees first, otherwise carve fresh blocks. Returns 1 when free is
 * non-empty afterwards. Owner thread only. */
int ym_slab_refill(ym_slab_t* slab, ym_constructor_t constructor, size_t constructor_size)
{
	assert(slab != NULL);

	if (ym_slab_collect_local(slab))
		return 1;

	return (ym_slab_carve(slab, constructor, constructor_size) > 0) ? 1 : 0;
}