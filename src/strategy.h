#ifndef YM_STRATEGY_H
#define YM_STRATEGY_H

#include "heap.h"
#include "ym_slab.h"

/* Strategy B and C entry points (docs/DESIGN.md sections 12.5.2 and 12.5.3).
 * A B or C class serves its blocks from a slab pool through a pseudo-slab
 * bound to the calling thread's class queue. */

/* Strategy C (magazines and depot) constants (docs/DESIGN.md section
 * 12.5.4): a magazine is a chain of exactly YM_MAGAZINE_SIZE blocks, and the
 * depot of one class holds up to YM_DEPOT_MAGAZINES_MAXIMUM of them. */
#define YM_MAGAZINE_SIZE 32
#define YM_DEPOT_MAGAZINES_MAXIMUM 64

/* Tests only: number of magazines on the depot of class_index. Takes the
 * depot pool lock. */
uint32_t ym_strategy_debug_depot_count(unsigned class_index);

/* Malloc slow path for a B or C class (section 12.5.2): binds the pseudo-slab
 * on first use, then serves the block from the class's pool batch. Returns
 * NULL when the pool refuses memory. Owner thread only. */
void* ym_strategy_allocate_slow(ym_heap_t* heap, unsigned class_index);

/* Remote free of a B or C block (section 12.5.2); slab is the block's real
 * pool slab. Any thread, but it only touches the calling thread's own heap:
 * a thread without a heap (&ym_empty_heap) returns the block straight to the
 * pool under the pool lock. */
void ym_strategy_free(ym_heap_t* heap, ym_slab_t* slab, void* pointer);

/* Thread exit for a B or C class (section 12.5.3): returns every block on
 * the pseudo-slab's free and local_free chains to the pool, then unbinds the
 * class. Owner thread only. */
void ym_strategy_release_class(ym_heap_t* heap, unsigned class_index);

#endif