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

/* Pushes the chain first..last onto slab->remote_free with one CAS loop
 * (docs/DESIGN.md 6.1). The chain is already linked through link_offset;
 * last's link is overwritten with the old head on every iteration. When the
 * state was WATCH the CAS stores BUSY and the function returns 1, telling
 * the caller to notify the owner (6.3); the state stays BUSY until the
 * caller finishes with ym_slab_finish_notify.
 *
 * ABA cannot happen: producers only ever push and never pop, and the single
 * consumer (the owner) takes the whole list with one CAS instead of popping
 * nodes, so a producer's expected value can only go stale in a way that
 * makes its CAS fail. If the value ever returned to the expected bits, the
 * head pointer would be the same block the producer read, and prepending to
 * it is still the correct push. */
int ym_slab_remote_push(ym_slab_t* slab, ym_block_t* first, ym_block_t* last, uint32_t count)
{
	assert(slab != NULL);
	assert(first != NULL);
	assert(last != NULL);
	assert(count >= 1);
	(void)count; /* only the assert above uses it; release builds drop the assert */

	uintptr_t old_value = ym_atomic_load_relaxed(&slab->remote_free);
	for (;;)
	{
		uintptr_t state = old_value & YM_NOTIFY_MASK;
		ym_block_t* old_head = (ym_block_t*)(old_value & ~YM_NOTIFY_MASK);
		ym_block_set_next(slab, last, old_head);
		uintptr_t new_state = (state == YM_NOTIFY_WATCH) ? YM_NOTIFY_BUSY : state;
		uintptr_t new_value = (uintptr_t)first | new_state;
		/* acq_rel: the release side publishes the block links to the owner's
		 * acq_rel CAS in ym_slab_collect_remote (6.4); the acquire side reads
		 * the state bits the owner's try_watch wrote, so a pusher that sees
		 * WATCH is ordered after the owner's watch and before its
		 * heap_notify_owner writes (6.3). */
		if (ym_atomic_cas_weak_acq_rel(&slab->remote_free, &old_value, new_value))
			return (state == YM_NOTIFY_WATCH) ? 1 : 0;
	}
}

/* Finishes a notification (docs/DESIGN.md 6.3 step 3): CAS loop changing the
 * state bits from BUSY to NONE while keeping the pointer bits, so blocks
 * pushed during the notification stay visible to the owner's collect.
 *
 * ABA cannot happen: only the single winner of the WATCH to BUSY CAS in
 * ym_slab_remote_push reaches BUSY for a given watch cycle, and BUSY is only
 * ever left by this function, so the state bits cleared here always belong
 * to this pusher's cycle. Pointer bits may change underneath (other
 * producers keep pushing); the CAS simply reloads and keeps the new ones. */
void ym_slab_finish_notify(ym_slab_t* slab)
{
	assert(slab != NULL);

	uintptr_t old_value = ym_atomic_load_relaxed(&slab->remote_free);
	for (;;)
	{
		uintptr_t state = old_value & YM_NOTIFY_MASK;
		if (state != YM_NOTIFY_BUSY)
			return; /* already finished, or never started: nothing to do */

		uintptr_t new_value = (old_value & ~YM_NOTIFY_MASK) | YM_NOTIFY_NONE;
		/* release: pairs with the acquire CAS in ym_slab_try_watch and the
		 * acquire loads in the owner's collect (6.3, 6.4) */
		if (ym_atomic_cas_weak_release(&slab->remote_free, &old_value, new_value))
			return;
	}
}

/* Takes the whole remote_free chain with a CAS loop, keeping the state bits
 * (docs/DESIGN.md 6.4 steps 1-2), appends it to local_free and subtracts the
 * block count from used. Owner thread only.
 *
 * ABA cannot happen: the owner is the only consumer and never pops single
 * nodes, it takes the whole list with one CAS, so a stale expected value can
 * only make the CAS fail and loop. */
uint32_t ym_slab_collect_remote(ym_slab_t* slab)
{
	assert(slab != NULL);

	uintptr_t value = ym_atomic_load_relaxed(&slab->remote_free);
	if ((value & ~YM_NOTIFY_MASK) == 0)
		return 0; /* no pointer bits: nothing to collect */

	for (;;)
	{
		uintptr_t desired = value & YM_NOTIFY_MASK; /* drop the pointer bits, keep the state */
		/* acq_rel: pairs with the release CAS in ym_slab_remote_push (6.1),
		 * so the pushed block links are visible to the walk below */
		if (ym_atomic_cas_weak_acq_rel(&slab->remote_free, &value, desired))
			break;
	}

	ym_block_t* head = (ym_block_t*)(value & ~YM_NOTIFY_MASK);
	ym_block_t* block = head;
	ym_block_t* tail = head;
	uint32_t count = 0;
	while (block != NULL)
	{
		tail = block;
		block = ym_block_next(slab, block);
		count++;
	}

	assert(count >= 1);                /* the pointer bits were non-zero */
	assert(count <= slab->reserved);   /* corrupted list or double free */

	ym_block_set_next(slab, tail, slab->local_free);
	slab->local_free = head;
	slab->used -= count;
	return count;
}

/* Full collect (docs/DESIGN.md 6.4): take the remote chain, then move
 * local_free onto free when it is empty. Returns 1 if free is non-empty
 * afterwards. Owner thread only. */
int ym_slab_collect(ym_slab_t* slab)
{
	assert(slab != NULL);

	ym_slab_collect_remote(slab);
	return ym_slab_collect_local(slab);
}

/* Moves the slab to its full list (docs/DESIGN.md 6.3): CAS remote_free from
 * exactly YM_NOTIFY_NONE (no pointer, state NONE) to YM_NOTIFY_WATCH.
 * Failing means blocks arrived or the state is BUSY; the caller must then
 * collect instead of moving the slab. Owner thread only. */
int ym_slab_try_watch(ym_slab_t* slab)
{
	assert(slab != NULL);

	uintptr_t expected = YM_NOTIFY_NONE;
	uintptr_t desired = YM_NOTIFY_WATCH;
	/* acq_rel: pairs with the release CAS in ym_slab_finish_notify, so a
	 * notification finishing right now is fully visible */
	return ym_atomic_cas_strong_acq_rel(&slab->remote_free, &expected, desired) ? 1 : 0;
}

/* Clears the WATCH state when the owner takes the slab off its full list
 * (docs/DESIGN.md 6.3), keeping the pointer bits. BUSY means a pusher is
 * notifying and will finish on its own; NONE needs no change. Owner thread
 * only.
 *
 * ABA cannot happen: only this owner thread moves the state to WATCH and
 * back to NONE, and both happen on the same thread, so no other thread can
 * restore WATCH between the load and the CAS. */
void ym_slab_unwatch(ym_slab_t* slab)
{
	assert(slab != NULL);

	uintptr_t value = ym_atomic_load_relaxed(&slab->remote_free);
	for (;;)
	{
		uintptr_t state = value & YM_NOTIFY_MASK;
		if (state != YM_NOTIFY_WATCH)
			return;

		uintptr_t desired = (value & ~YM_NOTIFY_MASK) | YM_NOTIFY_NONE;
		/* acq_rel: pairs with the release CAS in ym_slab_remote_push, so a
		 * pusher that raced this unwatch has its blocks visible */
		if (ym_atomic_cas_weak_acq_rel(&slab->remote_free, &value, desired))
			return;
	}
}

/* Current notify state bits of remote_free (docs/DESIGN.md 6.3). Any thread. */
uintptr_t ym_slab_notify_state(const ym_slab_t* slab)
{
	assert(slab != NULL);

	/* acquire: pairs with the release CASes in ym_slab_remote_push and
	 * ym_slab_finish_notify */
	return ym_atomic_load_acquire(&slab->remote_free) & YM_NOTIFY_MASK;
}