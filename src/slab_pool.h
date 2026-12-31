#ifndef YM_SLAB_POOL_H
#define YM_SLAB_POOL_H

#include <stdint.h>

#include "heap.h"
#include "platform/lock.h"
#include "segment.h"

/* Slab pools (docs/DESIGN.md section 12.5.1): one building block shared by
 * strategies B and C. A pool owns an ordinary heap from ym_heap_create,
 * never bound to a thread, and reuses the heap's slab machinery
 * (ym_heap_new_slab, ym_slab_refill, ym_slab_push_local,
 * ym_heap_retire_slab) unchanged, always under pool->lock. */

typedef struct ym_slab_pool_s
{
	ym_lock_t lock;   /* guards owner, the owner's lists and segments, and every slab the pool owns */
	ym_heap_t* owner; /* pool heap from ym_heap_create, created on first take under lock; never bound to a thread */
} ym_slab_pool_t;

#define YM_SLAB_POOL_INITIALIZER { YM_LOCK_INITIALIZER, NULL }

/* Strategy B (shared slabs). */
extern ym_slab_pool_t ym_shared_pool;
/* Strategy C (depot backing store). */
extern ym_slab_pool_t ym_depot_pool;

/* Takes up to maximum (>= 1) blocks of class_index, chained through ->next
 * (last->next == NULL). Returns the count, 0 only when the OS refuses
 * memory. All work happens under pool->lock. */
uint32_t ym_slab_pool_take(ym_slab_pool_t* pool, unsigned class_index, uint32_t maximum, ym_block_t** first, ym_block_t** last);

/* Gives back count blocks chained through ->next starting at first; each
 * block goes to its own slab. All work happens under pool->lock. */
void ym_slab_pool_return(ym_slab_pool_t* pool, ym_block_t* first, uint32_t count);

/* Tests only: number of slabs on the pool heap's active plus full list for
 * class_index. */
unsigned ym_slab_pool_debug_slab_count(ym_slab_pool_t* pool, unsigned class_index);

#endif