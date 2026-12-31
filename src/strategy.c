#include "strategy.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "heap.h"
#include "size_class.h"
#include "slab_pool.h"
#include "ym_slab.h"

/* Strategy B implementation (docs/DESIGN.md sections 12.5.2 and 12.5.3).
 * Strategy C lands in the next task and aborts through
 * strategy_c_unsupported() below. Everything here is owner-thread only
 * except ym_strategy_free, which touches only the calling thread's own heap
 * (or nothing at all for &ym_empty_heap). */

/* Aborts with a clear message until strategy C lands (section 12.5.4). */
static YM_COLD YM_NOINLINE void strategy_c_unsupported(void)
{
	ssize_t written = write(STDERR_FILENO, "ymalloc: strategy C not implemented\n", 36);
	(void)written;
	abort();
}

/* The slab pool backing one strategy (section 12.5.1). */
static ym_slab_pool_t* strategy_pool_for(uint8_t strategy)
{
	if (strategy == YM_STRATEGY_B)
		return &ym_shared_pool;
	strategy_c_unsupported();
	return NULL; /* unreachable: strategy_c_unsupported aborts */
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

/* Malloc slow path for a B or C class (section 12.5.3): the thread's recent
 * frees move back to the free list, else a batch comes from the pool. Owner
 * thread only. */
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
		slab->free = slab->local_free;
		slab->local_free = NULL;
		pseudo->local_count = 0;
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

/* Remote free of a B or C block (sections 12.5.2 and 12.5.3): the block goes
 * onto the freeing thread's own pseudo-slab local_free; a full local list
 * sheds a batch back to the pool. */
void ym_strategy_free(ym_heap_t* heap, ym_slab_t* slab, void* pointer)
{
	assert(slab != NULL);
	assert(pointer != NULL);

	ym_slab_pool_t* pool = strategy_pool_for(slab->strategy);

	if (heap == &ym_empty_heap)
	{
		ym_block_t* block = (ym_block_t*)pointer;
		block->next = NULL;
		ym_slab_pool_return(pool, block, 1);
		return;
	}

	ym_pseudo_slab_t* pseudo = strategy_bind_pseudo(heap, slab->class_index);
	/* Push onto local_free by hand instead of ym_slab_push_local: the block
	 * was not necessarily popped from this thread's pseudo-slab (a cross-thread
	 * free lands here, section 12.5.2), so used does not count it, and the
	 * pseudo-slab's used is never read. */
	ym_block_t* block = (ym_block_t*)pointer;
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