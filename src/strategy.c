#include "strategy.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "heap.h"
#include "platform/lock.h"
#include "size_class.h"
#include "slab_pool.h"
#include "ym_slab.h"

/* Strategy B and C implementation (docs/DESIGN.md sections 12.5.2, 12.5.3
 * and 12.5.4). Everything here is owner-thread only except ym_strategy_free,
 * which touches only the calling thread's own heap (or nothing at all for
 * &ym_empty_heap), and the strategy C depot, guarded by ym_depot_pool.lock. */

/* The strategy C depot (section 12.5.4): per class, up to
 * YM_DEPOT_MAGAZINES_MAXIMUM full magazines of YM_MAGAZINE_SIZE blocks each,
 * used as a stack. Every entry is the first block of a chain linked through
 * next whose last block has next == NULL. Guarded by ym_depot_pool.lock:
 * every read and write of both arrays happens under that lock. */
static ym_block_t* depot_magazines[YM_SIZE_CLASS_COUNT][YM_DEPOT_MAGAZINES_MAXIMUM];
static uint32_t depot_counts[YM_SIZE_CLASS_COUNT];

/* The slab pool backing one strategy (section 12.5.1). */
static ym_slab_pool_t* strategy_pool_for(uint8_t strategy)
{
	if (strategy == YM_STRATEGY_B)
		return &ym_shared_pool;
	return &ym_depot_pool;
}

/* Pops a magazine from the depot. Caller holds ym_depot_pool.lock. Returns
 * NULL when the depot is empty. */
static ym_block_t* depot_pop(unsigned class_index)
{
	if (depot_counts[class_index] == 0)
		return NULL;
	depot_counts[class_index]--;
	ym_block_t* magazine = depot_magazines[class_index][depot_counts[class_index]];
	depot_magazines[class_index][depot_counts[class_index]] = NULL;
	return magazine;
}

/* Pushes a full magazine onto the depot. Caller holds ym_depot_pool.lock.
 * Returns 0 when the depot is full and the caller must return the blocks to
 * the pool itself: ym_slab_pool_return takes the same lock, so that call
 * happens after the lock is released. */
static int depot_push(unsigned class_index, ym_block_t* magazine)
{
	if (depot_counts[class_index] >= YM_DEPOT_MAGAZINES_MAXIMUM)
		return 0;
	depot_magazines[class_index][depot_counts[class_index]] = magazine;
	depot_counts[class_index]++;
	return 1;
}

uint32_t ym_strategy_debug_depot_count(unsigned class_index)
{
	assert(class_index < YM_SIZE_CLASS_COUNT);
	ym_lock_acquire(&ym_depot_pool.lock);
	uint32_t count = depot_counts[class_index];
	ym_lock_release(&ym_depot_pool.lock);
	return count;
}

/* Binds the pseudo-slab of class_index on heap when the class is not bound
 * yet (section 12.5.2): the first B or C allocation or remote free of the
 * class in this heap takes the next unused entry. Owner thread only. */
static ym_pseudo_slab_t* strategy_bind_pseudo(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);
	assert(heap != &ym_empty_heap);
	assert(class_index < YM_SIZE_CLASS_COUNT);

	ym_class_queue_t* queue = &heap->queues[class_index];
	if (queue->pseudo != NULL)
		return queue->pseudo;

	assert(heap->pseudo_count < YM_PSEUDO_SLAB_LIMIT);
	ym_pseudo_slab_t* pseudo = &heap->pseudo_slabs[heap->pseudo_count++];
	memset(pseudo, 0, sizeof(*pseudo));

	const ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
	pseudo->slab.object_size = descriptor->object_size;
	pseudo->slab.class_index = (uint16_t)class_index;
	pseudo->slab.strategy = descriptor->strategy;
	/* owner stays NULL: the pseudo-slab is never inside a segment and no
	 * other thread ever reaches it (section 12.5.2). */
	pseudo->class_index = class_index;

	queue->active = &pseudo->slab;
	queue->pseudo = pseudo;
	ym_heap_update_direct(heap, class_index);
	return pseudo;
}

/* Malloc slow path for a B or C class (sections 12.5.3 and 12.5.4): the
 * thread's recent frees move back to the free list, else a magazine comes
 * from the class's depot (C) or a batch from the pool. Owner thread only. */
void* ym_strategy_allocate_slow(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);
	assert(heap != &ym_empty_heap);
	assert(class_index < YM_SIZE_CLASS_COUNT);

	ym_pseudo_slab_t* pseudo = strategy_bind_pseudo(heap, class_index);
	ym_slab_t* slab = &pseudo->slab;
	ym_slab_pool_t* pool = strategy_pool_for(slab->strategy);

	if (slab->local_free != NULL)
	{
		pseudo->free_count = pseudo->local_count;
		slab->free = slab->local_free;
		slab->local_free = NULL;
		pseudo->local_count = 0;
	}
	else if (slab->strategy == YM_STRATEGY_C)
	{
		ym_lock_acquire(&ym_depot_pool.lock);
		ym_block_t* magazine = depot_pop(class_index);
		ym_lock_release(&ym_depot_pool.lock);

		if (magazine != NULL)
		{
			slab->free = magazine;
			pseudo->free_count = YM_MAGAZINE_SIZE;
		}
		else
		{
			ym_block_t* first = NULL;
			ym_block_t* last = NULL;
			uint32_t count = ym_slab_pool_take(pool, class_index, YM_MAGAZINE_SIZE, &first, &last);
			if (count == 0)
				return NULL;
			assert(last != NULL);
			last->next = NULL; /* take guarantees it; the assert locks it in */
			slab->free = first;
			pseudo->free_count = count;
		}
	}
	else
	{
		ym_block_t* first = NULL;
		ym_block_t* last = NULL;
		uint32_t count = ym_slab_pool_take(pool, class_index, YM_POOL_BATCH, &first, &last);
		if (count == 0)
			return NULL;
		assert(last != NULL);
		last->next = NULL; /* take guarantees it; the assert locks it in */
		slab->free = first;
	}

	return ym_slab_pop(slab);
}

/* Strategy C free (section 12.5.4): the block pushes onto the freeing
 * thread's previous magazine (local_free); a full previous magazine sheds to
 * the class's depot, or back to the pool when the depot is full. Any thread,
 * but it only touches the calling thread's own heap. */
static void strategy_free_c(ym_heap_t* heap, ym_slab_t* slab, ym_block_t* block)
{
	ym_pseudo_slab_t* pseudo = strategy_bind_pseudo(heap, slab->class_index);

	if (pseudo->local_count < YM_MAGAZINE_SIZE)
	{
		ym_block_set_next(&pseudo->slab, block, pseudo->slab.local_free);
		pseudo->slab.local_free = block;
		pseudo->local_count++;
		return;
	}

	/* local_free holds a full magazine: detach it and shed it to the depot.
	 * ym_slab_pool_return takes the depot lock, so a full depot sends the
	 * blocks to the pool only after the lock is released. */
	ym_block_t* magazine = (ym_block_t*)pseudo->slab.local_free;
	pseudo->slab.local_free = NULL;
	pseudo->local_count = 0;

	ym_lock_acquire(&ym_depot_pool.lock);
	int pushed = depot_push(slab->class_index, magazine);
	ym_lock_release(&ym_depot_pool.lock);

	if (!pushed)
		ym_slab_pool_return(&ym_depot_pool, magazine, YM_MAGAZINE_SIZE);

	ym_block_set_next(&pseudo->slab, block, NULL);
	pseudo->slab.local_free = block;
	pseudo->local_count = 1;
}

/* Remote free of a B or C block (sections 12.5.2, 12.5.3 and 12.5.4): the
 * block goes onto the freeing thread's own pseudo-slab; a full previous
 * magazine sheds to the depot (C) or the local list sheds a batch back to
 * the pool (B). */
void ym_strategy_free(ym_heap_t* heap, ym_slab_t* slab, void* pointer)
{
	assert(slab != NULL);
	assert(pointer != NULL);

	ym_slab_pool_t* pool = strategy_pool_for(slab->strategy);
	ym_block_t* block = (ym_block_t*)pointer;

	if (heap == &ym_empty_heap)
	{
		block->next = NULL;
		ym_slab_pool_return(pool, block, 1);
		return;
	}

	if (slab->strategy == YM_STRATEGY_C)
	{
		strategy_free_c(heap, slab, block);
		return;
	}

	/* Push onto local_free by hand instead of ym_slab_push_local: the block
	 * was not necessarily popped from this thread's pseudo-slab (a cross-thread
	 * free lands here, section 12.5.2), so used does not count it, and the
	 * pseudo-slab's used is never read. */
	ym_pseudo_slab_t* pseudo = strategy_bind_pseudo(heap, slab->class_index);
	ym_block_set_next(&pseudo->slab, block, pseudo->slab.local_free);
	pseudo->slab.local_free = block;
	pseudo->local_count++;

	if (pseudo->local_count >= 2 * YM_POOL_BATCH)
	{
		/* Detach YM_POOL_BATCH blocks from the head of local_free. */
		ym_block_t* first = (ym_block_t*)pseudo->slab.local_free;
		ym_block_t* cursor = first;
		for (uint32_t index = 1; index < YM_POOL_BATCH; index++)
			cursor = cursor->next;
		assert(cursor != NULL);
		ym_block_t* remaining = cursor->next;
		cursor->next = NULL;
		pseudo->slab.local_free = remaining;
		pseudo->local_count -= YM_POOL_BATCH;
		ym_slab_pool_return(pool, first, YM_POOL_BATCH);
	}
}

/* Thread exit for a B or C class (section 12.5.3): every block on the
 * pseudo-slab's free and local_free chains goes back to the pool, then the
 * class is unbound. Owner thread only. */
void ym_strategy_release_class(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);
	assert(heap != &ym_empty_heap);
	assert(class_index < YM_SIZE_CLASS_COUNT);

	ym_class_queue_t* queue = &heap->queues[class_index];
	ym_pseudo_slab_t* pseudo = queue->pseudo;
	assert(pseudo != NULL);

	ym_slab_pool_t* pool = strategy_pool_for(pseudo->slab.strategy);
	ym_slab_t* slab = &pseudo->slab;

	ym_block_t* free_first = (ym_block_t*)slab->free;
	uint32_t free_count = 0;
	for (ym_block_t* block = free_first; block != NULL; block = block->next)
	{
		if (block->next == NULL)
		{
			ym_slab_pool_return(pool, free_first, free_count + 1);
			break;
		}
		free_count++;
	}

	ym_block_t* local_first = (ym_block_t*)slab->local_free;
	if (local_first != NULL)
		ym_slab_pool_return(pool, local_first, pseudo->local_count);

	slab->free = NULL;
	slab->local_free = NULL;
	pseudo->free_count = 0;
	pseudo->local_count = 0;

	queue->active = NULL;
	queue->pseudo = NULL;
	ym_heap_update_direct(heap, class_index);
}