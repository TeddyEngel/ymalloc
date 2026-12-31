#include "slab_pool.h"

#include <assert.h>
#include <stdint.h>

#include "heap.h"
#include "size_class.h"
#include "ym_slab.h"

/* Slab pool implementation (docs/DESIGN.md section 12.5.1). The pool heap
 * is an ordinary heap that no thread ever binds, so its slabs have
 * owner == pool->owner, which no thread's heap equals: a ym_free of a pool
 * block always reaches ym_heap_free_remote. Pool slabs never receive remote
 * pushes, so their notify state stays NONE and ym_slab_can_retire always
 * holds; the take and return paths below still assert it. */

ym_slab_pool_t ym_shared_pool = YM_SLAB_POOL_INITIALIZER;
ym_slab_pool_t ym_depot_pool = YM_SLAB_POOL_INITIALIZER;

uint32_t ym_slab_pool_take(ym_slab_pool_t* pool, unsigned class_index, uint32_t maximum, ym_block_t** first, ym_block_t** last)
{
	assert(pool != NULL);
	assert(first != NULL);
	assert(last != NULL);
	assert(maximum >= 1);
	assert(class_index < YM_SIZE_CLASS_COUNT);

	ym_lock_acquire(&pool->lock);

	if (pool->owner == NULL)
	{
		pool->owner = ym_heap_create();
		if (pool->owner == NULL)
		{
			ym_lock_release(&pool->lock);
			return 0;
		}
	}

	ym_heap_t* owner = pool->owner;
	ym_block_t* chain_first = NULL;
	ym_block_t* chain_last = NULL;
	uint32_t count = 0;

	while (count < maximum)
	{
		ym_slab_t* slab = owner->queues[class_index].active;
		if (slab == NULL)
		{
			slab = ym_heap_new_slab(owner, class_index);
			if (slab == NULL)
				break;
		}

		if (slab->free == NULL)
		{
			if (!ym_slab_refill(slab, NULL, 0))
			{
				/* Exhausted: park the slab on the full list and move on. */
				ym_heap_queue_remove(owner, &owner->queues[class_index].active, slab, class_index);
				slab->in_full = 1;
				ym_heap_queue_push_front(owner, &owner->queues[class_index].full, slab, class_index);
				continue;
			}
		}

		void* block = ym_slab_pop(slab);
		if (block == NULL)
			break; /* unreachable: slab->free was non-NULL */

		ym_block_t* block_link = (ym_block_t*)block;
		block_link->next = NULL;
		if (chain_first == NULL)
			chain_first = block_link;
		else
			chain_last->next = block_link;
		chain_last = block_link;
		count++;
	}

	ym_lock_release(&pool->lock);

	*first = chain_first;
	*last = chain_last;
	return count;
}

void ym_slab_pool_return(ym_slab_pool_t* pool, ym_block_t* first, uint32_t count)
{
	assert(pool != NULL);
	assert(count == 0 || first != NULL);

	if (count == 0)
		return;

	ym_lock_acquire(&pool->lock);

	ym_heap_t* owner = pool->owner;
	assert(owner != NULL);

	ym_block_t* block = first;
	for (uint32_t index = 0; index < count && block != NULL; index++)
	{
		/* Read the chain link before ym_slab_push_local overwrites it. */
		ym_block_t* next = block->next;

		ym_slab_t* slab = ym_slab_of(ym_segment_of(block), block);
		ym_slab_push_local(slab, block);

		if (slab->in_full)
		{
			ym_heap_queue_remove(owner, &owner->queues[slab->class_index].full, slab, slab->class_index);
			slab->in_full = 0;
			ym_heap_queue_push_front(owner, &owner->queues[slab->class_index].active, slab, slab->class_index);
		}

		if (slab->used == 0 && (slab->next != NULL || slab->previous != NULL))
		{
			/* Pool slabs never get remote pushes, so retire is always
			 * allowed; the assert locks that in. */
			assert(ym_slab_can_retire(slab));
			ym_heap_retire_slab(owner, slab);
		}

		block = next;
	}

	ym_lock_release(&pool->lock);
}

unsigned ym_slab_pool_debug_slab_count(ym_slab_pool_t* pool, unsigned class_index)
{
	assert(pool != NULL);
	assert(class_index < YM_SIZE_CLASS_COUNT);

	ym_lock_acquire(&pool->lock);

	unsigned slab_count = 0;
	if (pool->owner != NULL)
	{
		for (ym_slab_t* slab = pool->owner->queues[class_index].active; slab != NULL; slab = slab->next)
			slab_count++;
		for (ym_slab_t* slab = pool->owner->queues[class_index].full; slab != NULL; slab = slab->next)
			slab_count++;
	}

	ym_lock_release(&pool->lock);
	return slab_count;
}