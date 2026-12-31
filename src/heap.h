#ifndef YM_HEAP_H
#define YM_HEAP_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "platform/thread.h"
#include "segment.h"
#include "size_class.h"
#if YM_TRACE
#include "trace.h"
#endif
#include "ym_slab.h"

/* Heap data structures (docs/DESIGN.md section 4). One heap per thread;
 * the malloc and free entry points land in a later task, so this header
 * carries the structures, the class descriptors, the empty heap and slab,
 * the queue helpers, the direct-table maintenance and slab acquisition. */

/* Maximum number of live ym_cache_t objects, and the number of open remote
 * free batches per heap (section 6.2). */
#define YM_CACHE_LIMIT 256
/* First descriptor index used by ym_cache classes; the medium size classes
 * occupy the range before it. */
#define YM_CACHE_CLASS_FIRST YM_SIZE_CLASS_COUNT
#define YM_CLASS_LIMIT (YM_CACHE_CLASS_FIRST + YM_CACHE_LIMIT)
#define YM_REMOTE_BATCH_COUNT 16
#define YM_REMOTE_BATCH_LIMIT 32
/* Maximum number of size classes that may use strategy B or C at once
 * (docs/DESIGN.md section 12.5); each bound class takes one pseudo-slab. */
#define YM_PSEUDO_SLAB_LIMIT 16
/* Blocks a strategy B thread takes from, or returns to, the shared pool in
 * one batch (section 12.5.3). */
#define YM_POOL_BATCH 32
/* Minimum number of objects a span holds (docs/DESIGN.md 12.1). Benchmarks
 * showed the slab lifecycle (take, init, watch CAS, unwatch CAS, retire)
 * firing every 8 objects made the 8192 B alloc 27 % slower than libmalloc;
 * at 32 objects per span it reaches parity and 16384/32768 B improve too. */
#define YM_SPAN_MINIMUM_OBJECTS 32

/* Per-class geometry (docs/DESIGN.md section 4.3). Entries 0 to
 * YM_SIZE_CLASS_COUNT - 1 are the size classes, filled from the size-class
 * table by ym_heap_library_initialize; YM_CACHE_CLASS_FIRST and up are the
 * cache entries, filled by ym_cache_create. */
typedef struct ym_class_descriptor_s
{
	uint32_t object_size;            /* footprint in the slab, including link padding */
	uint32_t link_offset;            /* section 3.3 */
	uint32_t constructed_size;       /* size passed to constructor and destructor (caches), else object_size */
	uint8_t strategy;                /* section 8 */
	uint8_t in_use;                  /* cache classes: 1 while the cache exists */
	uint8_t span_slabs;              /* slabs per span: 1 for classes up to 2048 B and caches, more for larger classes (12.1) */
	ym_constructor_t constructor;    /* NULL for malloc classes */
	ym_constructor_t destructor;     /* NULL for malloc classes */
} ym_class_descriptor_t;

/* Pseudo-slab (docs/DESIGN.md section 12.5.2): the per-class stand-in a
 * strategy B or C thread allocates from. It is never inside a segment and
 * its owner stays NULL. Owner thread only. */
typedef struct ym_pseudo_slab_s
{
	ym_slab_t slab;          /* the fast path pops slab.free; owner NULL, never inside a segment */
	uint32_t free_count;     /* C: blocks on slab.free when the magazine was loaded, B: unused */
	uint32_t local_count;    /* blocks on slab.local_free */
	unsigned class_index;
} ym_pseudo_slab_t;

/* Doubly linked active and full lists of one class (section 4.4). Both
 * lists are owner-thread only. */
typedef struct ym_class_queue_s
{
	ym_slab_t* active;     /* slabs that may have free blocks; head is the current slab */
	ym_slab_t* full;       /* slabs with no free blocks; remote frees bring them back through notification */
	struct ym_pseudo_slab_s* pseudo; /* bound pseudo-slab for B and C classes, NULL otherwise; owner only */
} ym_class_queue_t;

/* One open remote free batch (section 6.2). */
typedef struct ym_remote_batch_s
{
	ym_slab_t* slab;       /* NULL when the entry is empty */
	ym_block_t* first;
	ym_block_t* last;
	uint32_t count;
} ym_remote_batch_t;

typedef struct ym_remote_cache_s
{
	ym_remote_batch_t batches[YM_REMOTE_BATCH_COUNT];   /* 16 */
	uint32_t pending_batches;                           /* owner only: number of non-empty entries */
} ym_remote_cache_t;

typedef struct ym_heap_s
{
	ym_slab_t* direct[YM_DIRECT_COUNT];        /* size -> current slab for sizes <= 1024; never NULL */
	ym_class_queue_t queues[YM_CLASS_LIMIT];
	ym_pseudo_slab_t pseudo_slabs[YM_PSEUDO_SLAB_LIMIT]; /* one per bound B or C class, section 12.5.2; owner only */
	uint32_t pseudo_count;                     /* number of bound pseudo-slabs; owner only */
	ym_remote_cache_t remote_cache;            /* section 6.2 */
	ym_segment_t* segments;                    /* segments this heap carves slabs from */
	ym_segment_t* last_segment_with_free_slab; /* owner thread only: segment to try first in heap_new_slab */
	_Atomic(ym_slab_t*) notified_slabs;        /* MPSC stack of full slabs that received a remote free */
	struct ym_heap_s* pool_next;               /* heap pool link, under the pool lock */
	uint64_t thread_identifier;                /* for debugging and asserts */
#if YM_TRACE
	ym_trace_buffer_t trace;                   /* per-thread trace buffer (docs/DESIGN.md 13.2); owner thread appends, full buffers flush under the global trace lock */
#endif
} ym_heap_t;

/* Class descriptors, filled by ym_heap_library_initialize (section 4.3). */
extern ym_class_descriptor_t ym_class_descriptors[YM_CLASS_LIMIT];

/* Read-only fallback slab: free NULL, reserved 0, owner NULL (section 4.1).
 * Popping from it in the fast path finds free == NULL and falls into the
 * slow path, so no fast-path code ever tests for NULL. */
extern ym_slab_t ym_empty_slab;

/* Read-only fallback heap: every direct entry points at ym_empty_slab
 * (section 4.1). Only valid after ym_heap_library_initialize has run;
 * library_initialize fills direct[] at startup. A new thread's TLS heap
 * pointer starts here. */
extern ym_heap_t ym_empty_heap;

/* Fills the size-class descriptors (0 to YM_SIZE_CLASS_COUNT - 1) and the
 * direct entries of ym_empty_heap. Idempotent: protected by pthread_once.
 * Safe to call from any thread, any number of times. */
void ym_heap_library_initialize(void);

/* Sets the slow-path strategy of one size class (docs/DESIGN.md section
 * 12.5). Returns 0, or -1 when class_index is not a size class, strategy is
 * not YM_STRATEGY_A, YM_STRATEGY_B or YM_STRATEGY_C, or the change would
 * make more than YM_PSEUDO_SLAB_LIMIT classes non-A. Must be called before
 * any allocation of that class: a class already in use keeps its existing
 * slabs and the strategy byte only steers new ones. */
int ym_class_set_strategy(unsigned class_index, uint8_t strategy);

/* Reserves zeroed page-aligned memory for a new heap, points every direct
 * entry at ym_empty_slab, and returns it. NULL on failure. The heap has no
 * segments and no slabs until the first ym_heap_new_slab. */
ym_heap_t* ym_heap_create(void);

/* Releases every segment and the heap memory. Tests only: the owner must
 * hold no live objects and no other thread may reference the heap. Does
 * nothing for NULL or for &ym_empty_heap. */
void ym_heap_destroy_for_tests(ym_heap_t* heap);

/* Direct-table maintenance (section 4.2): no-op for classes whose size is
 * above YM_DIRECT_SIZE_MAXIMUM. Otherwise every direct entry whose class is
 * class_index is set to the head of queues[class_index].active, or to
 * ym_empty_slab when the list is empty. Owner thread only. */
void ym_heap_update_direct(ym_heap_t* heap, unsigned class_index);

/* Pushes slab at the front of *list, which must be either
 * &queues[class_index].active or &queues[class_index].full, and keeps
 * next/previous consistent. Calls ym_heap_update_direct when list is the
 * active list. Owner thread only. */
void ym_heap_queue_push_front(ym_heap_t* heap, ym_slab_t** list, ym_slab_t* slab, unsigned class_index);

/* Unlinks slab from *list (head, middle or tail) and sets the removed
 * slab's next and previous to NULL. Calls ym_heap_update_direct when list
 * is the active list. Owner thread only. */
void ym_heap_queue_remove(ym_heap_t* heap, ym_slab_t** list, ym_slab_t* slab, unsigned class_index);

/* Takes a slab from a segment with free slabs, creating and linking a new
 * segment when none has any (section 4.5), initialises it from the class
 * descriptor with owner = heap, and pushes it at the front of the class's
 * active list. Returns the slab, or NULL when the OS refuses memory.
 * Owner thread only; never call on &ym_empty_heap. */
ym_slab_t* ym_heap_new_slab(ym_heap_t* heap, unsigned class_index);

/* Retire mechanics (section 6.5); the caller checks the conditions (used
 * == 0, ym_slab_can_retire, not the only active slab). Removes the slab from
 * its class list (full when in_full, else active), clears in_full, runs
 * the class destructor on every carved block when the descriptor has one
 * (block i at start + i * object_size, called with constructed_size), then
 * returns the slab to its segment. Owner thread only. */
void ym_heap_retire_slab(ym_heap_t* heap, ym_slab_t* slab);

/* Heap of the calling thread; &ym_empty_heap when the slot is unset (section 7). */
YM_INLINE ym_heap_t* ym_heap_thread(void)
{
	void* value = ym_thread_slot_get();
	return value != NULL ? (ym_heap_t*)value : &ym_empty_heap;
}

/* Binds the calling thread's slot to a heap from the pool, or a new one (section 7). */
ym_heap_t* ym_heap_bind(void);

/* Moves notified full slabs back to the front of their active lists (section 6.3). */
void ym_heap_drain_notified(ym_heap_t* heap);

/* Exit/reap paths: after a collect, a full slab may hold free blocks whose
 * notification was never drained. When the slab is not retired, in_full and
 * free != NULL, move it off the full list, unwatch it and push it at the
 * front of the active list. Otherwise a no-op. Owner thread only. */
void ym_heap_unfull_if_free(ym_heap_t* heap, ym_slab_t* slab);

/* Malloc slow path for strategy A: collect, refill, watch, new slab (section 5.3). */
YM_COLD YM_NOINLINE void* ym_heap_allocate_slow(ym_heap_t* heap, unsigned class_index);

/* Owner free slow path: unwatch full slabs and retire empty ones (section 5.4). */
YM_COLD YM_NOINLINE void ym_heap_free_local_slow(ym_heap_t* heap, ym_slab_t* slab);

/* Remote free entry point; pushes the block and notifies the owner (section 6.1). */
void ym_heap_free_remote(ym_heap_t* heap, ym_slab_t* slab, void* pointer);

/* Flushes the heap's remote cache; a no-op until the batching task (section 6.2). */
void ym_heap_flush_remote(ym_heap_t* heap);

/* Number of heaps ym_heap_create handed out; tests only. */
size_t ym_heap_debug_created_count(void);

#endif