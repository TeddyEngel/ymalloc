/* Feature macros before any system header: pthread_once and the POSIX
 * declarations it needs are hidden under strict -std=c11 otherwise. */
#define _DARWIN_C_SOURCE 1
#define _DEFAULT_SOURCE 1

#include "heap.h"

#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

#include "large.h"
#include "platform/lock.h"
#include "platform/os.h"
#include "platform/thread.h"
#include "segment.h"
#include "size_class.h"
#if YM_TRACE
#include "trace.h"
#endif
#include "ym_slab.h"

/* Heap data structures and owner-thread helpers (docs/DESIGN.md section 4).
 *
 * The malloc and free entry points, the thread binding and the remote free
 * path land in later tasks; everything here is owner-thread only unless a
 * comment says otherwise. Nothing in this file allocates: all memory comes
 * from the platform layer. */

/* Class descriptors (section 4.3). Size-class entries are filled by
 * ym_heap_library_initialize; cache entries are filled by ym_cache_create. */
ym_class_descriptor_t ym_class_descriptors[YM_CLASS_LIMIT];

/* Read-only fallback slab (section 4.1): all zero, so free is NULL,
 * reserved is 0 and owner is NULL. Static storage guarantees the zeros. */
ym_slab_t ym_empty_slab;

/* Read-only fallback heap (section 4.1). Zero except for direct[], which
 * ym_heap_library_initialize fills with &ym_empty_slab; the heap is only
 * valid after that call has run. */
ym_heap_t ym_empty_heap;

/* Heaps whose threads exited (section 7). Protected by pool_lock. */
static ym_lock_t pool_lock = YM_LOCK_INITIALIZER;
static ym_heap_t* pool_head;
/* Number of heaps ym_heap_create handed out; tests only. */
static _Atomic size_t heap_created_count;
static void heap_thread_exit(void* value);

/* Rounded-up size of a heap allocation: one or more OS pages. */
static size_t heap_memory_size(void)
{
	size_t page_size = ym_os_page_size();
	return (sizeof(ym_heap_t) + page_size - 1) & ~(page_size - 1);
}

static pthread_once_t library_initialize_once = PTHREAD_ONCE_INIT;

/* Slabs per span for a class (docs/DESIGN.md 12.1): at least
 * YM_SPAN_MINIMUM_OBJECTS objects per span, at most 32 slabs (2 MiB). */
static uint8_t class_span_slabs(uint32_t class_size)
{
	uint32_t slabs = (uint32_t)((YM_SPAN_MINIMUM_OBJECTS * (uint64_t)class_size + YM_SLAB_SIZE - 1) / YM_SLAB_SIZE);
	if (slabs < 1)
		return 1;
	if (slabs > 32)
		return 32;
	return (uint8_t)slabs;
}

/* Fills the size-class descriptors and the direct entries of
 * ym_empty_heap. Runs exactly once, under pthread_once. */
static void library_initialize_body(void)
{
	for (unsigned class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		uint32_t class_size = (uint32_t)ym_size_class_size(class_index);
		ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
		descriptor->object_size = class_size;
		descriptor->link_offset = 0;
		descriptor->constructed_size = class_size;
		descriptor->strategy = YM_STRATEGY_A;
		descriptor->in_use = 1;
		descriptor->span_slabs = class_span_slabs(class_size);
		descriptor->constructor = NULL;
		descriptor->destructor = NULL;
	}

	for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
		ym_empty_heap.direct[index] = &ym_empty_slab;
}

void ym_heap_library_initialize(void)
{
	pthread_once(&library_initialize_once, library_initialize_body);
}

/* Reserves zeroed page-aligned memory for a new heap and points every
 * direct entry at ym_empty_slab. NULL on failure. */
ym_heap_t* ym_heap_create(void)
{
	ym_heap_t* heap = ym_os_reserve_aligned(heap_memory_size(), ym_os_page_size());
	if (heap == NULL)
		return NULL;

	ym_atomic_fetch_add_relaxed(&heap_created_count, 1); /* relaxed: test counter, no ordering needed */

#if YM_TRACE
	/* The trace buffer's records live in their own page-aligned
	 * reservation so the heap itself stays one allocation (13.2). */
	heap->trace.records = ym_trace_buffer_reserve();
	heap->trace.capacity = YM_TRACE_BUFFER_RECORDS;
	if (heap->trace.records == NULL)
	{
		ym_os_release(heap, heap_memory_size());
		return NULL;
	}
#endif

	/* The platform layer returns zeroed memory; only the direct table
	 * needs filling (4.1). */
	for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
		heap->direct[index] = &ym_empty_slab;

	return heap;
}

/* Releases every segment and the heap memory. Tests only. Does nothing for
 * NULL or for the static empty heap. */
void ym_heap_destroy_for_tests(ym_heap_t* heap)
{
	if (heap == NULL || heap == &ym_empty_heap)
		return;

	ym_segment_t* segment = heap->segments;
	while (segment != NULL)
	{
		ym_segment_t* next_segment = segment->next;
		ym_segment_destroy(segment);
		segment = next_segment;
	}

#if YM_TRACE
	if (heap->trace.records != NULL)
	{
		ym_os_release(heap->trace.records, ym_trace_buffer_allocation_size());
		heap->trace.records = NULL;
	}
#endif

	ym_os_release(heap, heap_memory_size());
}

/* Direct-table maintenance (section 4.2). No-op for classes above the
 * direct limit and for cache classes, which have no direct entries. */
void ym_heap_update_direct(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);

	if (class_index >= YM_SMALL_CLASS_COUNT)
		return;

	uint8_t first = ym_direct_first_index[class_index];
	uint8_t last = ym_direct_last_index[class_index];
	if (first > last)
		return;

	ym_slab_t* active = heap->queues[class_index].active;
	if (active == NULL)
		active = &ym_empty_slab;

	for (unsigned index = first; index <= last; index++)
		heap->direct[index] = active;
}

/* Pushes slab at the front of *list and keeps next/previous consistent
 * (section 4.4). Updates the direct table when list is the active list. */
void ym_heap_queue_push_front(ym_heap_t* heap, ym_slab_t** list, ym_slab_t* slab, unsigned class_index)
{
	assert(heap != NULL);
	assert(list != NULL);
	assert(slab != NULL);
	assert(class_index < YM_CLASS_LIMIT);

	slab->next = *list;
	slab->previous = NULL;
	if (*list != NULL)
		(*list)->previous = slab;
	*list = slab;

	if (list == &heap->queues[class_index].active)
		ym_heap_update_direct(heap, class_index);
}

/* Unlinks slab from *list, head, middle or tail, and clears the removed
 * slab's links (section 4.4). Updates the direct table when list is the
 * active list. */
void ym_heap_queue_remove(ym_heap_t* heap, ym_slab_t** list, ym_slab_t* slab, unsigned class_index)
{
	assert(heap != NULL);
	assert(list != NULL);
	assert(slab != NULL);
	assert(class_index < YM_CLASS_LIMIT);
	assert(*list != NULL);

	if (slab->previous != NULL)
		slab->previous->next = slab->next;
	else
		*list = slab->next;

	if (slab->next != NULL)
		slab->next->previous = slab->previous;

	slab->next = NULL;
	slab->previous = NULL;

	if (list == &heap->queues[class_index].active)
		ym_heap_update_direct(heap, class_index);
}

/* Returns a segment with a free run of count consecutive slabs, trying the
 * segment remembered from the last acquisition first, then walking the
 * heap's segment list. Creates a new segment and links it at the front when
 * none has such a run (section 4.5). NULL on failure. Owner thread only. */
static ym_segment_t* heap_segment_with_free_span(ym_heap_t* heap, unsigned count)
{
	ym_segment_t* segment = heap->last_segment_with_free_slab;
	if (segment != NULL && ym_segment_can_take_span(segment, count))
		return segment;

	for (segment = heap->segments; segment != NULL; segment = segment->next)
	{
		if (ym_segment_can_take_span(segment, count))
		{
			heap->last_segment_with_free_slab = segment;
			return segment;
		}
	}

	segment = ym_segment_create(heap);
	if (segment == NULL)
		return NULL;

	segment->next = heap->segments;
	heap->segments = segment;
	heap->last_segment_with_free_slab = segment;
	return segment;
}

/* Takes a span of descriptor->span_slabs slabs from a segment, initialises
 * the head from the class descriptor with owner = heap and pushes it at the
 * front of the class's active list (section 4.5). Returns the head, or NULL
 * when the OS refuses memory. */
ym_slab_t* ym_heap_new_slab(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);
	assert(heap != &ym_empty_heap);
	assert(class_index < YM_CLASS_LIMIT);
	assert(ym_class_descriptors[class_index].in_use);

	const ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
	unsigned span_slabs = descriptor->span_slabs;
	assert(span_slabs >= 1);

	ym_segment_t* segment = heap_segment_with_free_span(heap, span_slabs);
	if (segment == NULL)
		return NULL;

	ym_slab_t* slab = ym_segment_take_span(segment, span_slabs);
	if (slab == NULL)
		return NULL;

	ym_slab_initialize(slab, segment, heap, descriptor->object_size,
		descriptor->link_offset, (uint16_t)class_index, descriptor->strategy);

	ym_heap_queue_push_front(heap, &heap->queues[class_index].active, slab, class_index);
	return slab;
}

/* Retire mechanics (section 6.5); the caller checks the conditions. The
 * slab leaves its class list, its destructor (if any) runs on every carved
 * block, and the slab goes back to its segment's free mask. Owner thread
 * only. */
void ym_heap_retire_slab(ym_heap_t* heap, ym_slab_t* slab)
{
	assert(heap != NULL);
	assert(slab != NULL);
	assert(ym_slab_can_retire(slab));
	/* relaxed: debug-only check, the owner was published with a release
	 * store when the slab was initialised */
	assert(ym_atomic_load_relaxed(&slab->owner) == heap);

	if (slab->in_full)
		ym_heap_queue_remove(heap, &heap->queues[slab->class_index].full, slab, slab->class_index);
	else
		ym_heap_queue_remove(heap, &heap->queues[slab->class_index].active, slab, slab->class_index);
	slab->in_full = 0;

	const ym_class_descriptor_t* descriptor = &ym_class_descriptors[slab->class_index];
	if (descriptor->destructor != NULL)
	{
		for (uint32_t index = 0; index < slab->capacity; index++)
		{
			char* block = slab->start + (size_t)index * slab->object_size;
			descriptor->destructor(block, descriptor->constructed_size);
		}
	}

	ym_atomic_store_relaxed(&slab->remote_free, 0); /* relaxed: used == 0, no pusher exists */
	ym_segment_return_slab(slab);
}

/* Purges retired spans (docs/DESIGN.md 14.2): decommits the dirty slabs of
 * the segments whose retirement is old enough (or of every segment when
 * force), then unlinks and destroys the fully free segments beyond the first
 * YM_SEGMENT_CACHE of them in list order. Owner thread only. */
void ym_heap_purge(ym_heap_t* heap, uint64_t now, int force)
{
	assert(heap != NULL);
	assert(heap != &ym_empty_heap);

	for (ym_segment_t* segment = heap->segments; segment != NULL; segment = segment->next)
	{
		/* Stamping at the periodic check instead of at every retire saves
		 * a clock read per retire (measured 7 % on free of 32 KiB blocks);
		 * purges can only come later than the delay, never earlier. */
		if (segment->dirty_mask != 0 && segment->retire_time == 0)
			segment->retire_time = now;
		if (force || (segment->dirty_mask != 0 && now - segment->retire_time >= YM_PURGE_DELAY))
			ym_segment_purge(segment);
	}

	unsigned cached = 0;
	ym_segment_t* previous = NULL;
	ym_segment_t* segment = heap->segments;
	while (segment != NULL)
	{
		ym_segment_t* next_segment = segment->next;
		/* Same lazy stamping as above, before the release test. */
		if (segment->dirty_mask != 0 && segment->retire_time == 0)
			segment->retire_time = now;
		/* A segment counts as releasable only once its newest retirement is
		 * past the purge delay, so a free-everything, allocate-again cycle
		 * reuses its segments instead of mapping new ones. */
		int fully_free = segment->free_slab_count == YM_SLABS_PER_SEGMENT - 1 &&
			(force || now - segment->retire_time >= YM_PURGE_DELAY);
		if (!fully_free || cached < YM_SEGMENT_CACHE)
		{
			if (fully_free)
				cached++;
			previous = segment;
		}
		else
		{
			if (previous != NULL)
				previous->next = next_segment;
			else
				heap->segments = next_segment;
			if (heap->last_segment_with_free_slab == segment)
				heap->last_segment_with_free_slab = NULL;
			ym_segment_destroy(segment);
		}
		segment = next_segment;
	}
}
/* Library start-up (section 7): fills the descriptors and creates the TLS
 * key before any malloc runs. */
__attribute__((constructor(101)))
static void heap_library_constructor(void)
{
	ym_heap_library_initialize();
	ym_thread_slot_initialize(heap_thread_exit);
}

size_t ym_heap_debug_created_count(void)
{
	return ym_atomic_load_relaxed(&heap_created_count);
}

/* Binds the calling thread's slot (section 7): pops a heap from the pool
 * under the pool lock, or creates a new one when the pool is empty. */
ym_heap_t* ym_heap_bind(void)
{
	ym_heap_library_initialize();
	ym_thread_slot_initialize(heap_thread_exit);

	ym_lock_acquire(&pool_lock);
	ym_heap_t* heap = pool_head;
	if (heap != NULL)
	{
		pool_head = heap->pool_next;
		heap->pool_next = NULL;
	}
	ym_lock_release(&pool_lock);

	if (heap == NULL)
		heap = ym_heap_create();
	if (heap == NULL)
		return NULL;

#if YM_TRACE
	/* A pooled heap was flushed at its owner's exit; start the new
	 * owner's trace buffer fresh so its records get a new thread
	 * number (docs/DESIGN.md 13.2). */
	heap->trace.count = 0;
	heap->trace.thread = 0;
#endif

	ym_thread_slot_set(heap);
	return heap;
}

/* Collects every slab on one class list and retires the empty ones
 * (section 7, thread exit). */
static void heap_exit_walk_list(ym_heap_t* heap, ym_slab_t** list)
{
	ym_slab_t* slab = *list;
	while (slab != NULL)
	{
		ym_slab_t* next = slab->next;
		ym_slab_collect(slab);
		if (slab->used == 0 && ym_slab_can_retire(slab))
			ym_heap_retire_slab(heap, slab);
		else
			ym_heap_unfull_if_free(heap, slab);
		slab = next;
	}
}

/* Exit/reap bounce-back (section 6.3): a collected full slab whose free
 * list is no longer empty belongs on the active list, even when no
 * notification is pending. Owner thread only. */
void ym_heap_unfull_if_free(ym_heap_t* heap, ym_slab_t* slab)
{
	assert(heap != NULL);
	assert(slab != NULL);

	if (!slab->in_full || slab->free == NULL)
		return;

	ym_heap_queue_remove(heap, &heap->queues[slab->class_index].full, slab, slab->class_index);
	slab->in_full = 0;
	ym_slab_unwatch(slab);
	ym_heap_queue_push_front(heap, &heap->queues[slab->class_index].active, slab, slab->class_index);
}

/* Thread-exit destructor (section 7): flush, drain, collect and retire
 * every slab, then push the heap onto the pool. */
static void heap_thread_exit(void* value)
{
	ym_heap_t* heap = (ym_heap_t*)value;
	if (heap == NULL || heap == &ym_empty_heap)
		return;

#if YM_TRACE
	/* The heap may go back to the pool; its trace records must reach the
	 * file before another thread binds it (docs/DESIGN.md 13.2). */
	ym_trace_buffer_flush(&heap->trace, ym_trace_file_descriptor());
#endif

	ym_heap_flush_remote(heap);
	ym_heap_drain_notified(heap);

	for (unsigned class_index = 0; class_index < YM_CLASS_LIMIT; class_index++)
	{
		heap_exit_walk_list(heap, &heap->queues[class_index].active);
		heap_exit_walk_list(heap, &heap->queues[class_index].full);
	}

	/* Not forced: programs that create threads per task adopt pooled heaps
	 * right away, and a forced purge here made every new thread refault its
	 * memory (cache_scratch with 8 threads 10 % slower). Spans past the
	 * delay still go back; ym_collect() forces the rest (14.2). */
	ym_heap_purge(heap, ym_os_now_coarse_nanoseconds(), 0);

	/* pthread_setspecific may allocate on some platforms; the heap must
	 * never be both in the pool and in this thread's slot. */
	ym_thread_slot_set(NULL);

	ym_lock_acquire(&pool_lock);
	heap->pool_next = pool_head;
	pool_head = heap;
	ym_lock_release(&pool_lock);
}

/* Moves every slab on the notified list back to the front of its class's
 * active list (section 6.3). Owner thread only. */
void ym_heap_drain_notified(ym_heap_t* heap)
{
	/* relaxed peek: skips the exchange when nothing is pending. A notification
	 * that lands right after the peek is picked up by the next slow path, same
	 * as if it had landed after the exchange. */
	if (ym_atomic_load_relaxed(&heap->notified_slabs) == NULL)
		return;

	/* acquire: pairs with the release CAS in heap_notify_owner */
	ym_slab_t* slab = ym_atomic_exchange_acquire(&heap->notified_slabs, NULL);
	while (slab != NULL)
	{
		ym_slab_t* next = slab->notify_next; /* read before the clear: the release CAS must not sink this plain read */
		ym_slab_clear_notified(slab);
		if (slab->in_full)
		{
			ym_heap_queue_remove(heap, &heap->queues[slab->class_index].full, slab, slab->class_index);
			slab->in_full = 0;
			ym_heap_queue_push_front(heap, &heap->queues[slab->class_index].active, slab, slab->class_index);
		}
		slab = next;
	}
}

/* Periodic purge trigger (14.2): every YM_PURGE_INTERVAL ticks reads the
 * coarse clock and walks the segments at most once per
 * YM_PURGE_CHECK_INTERVAL. Owner thread only. */
static void heap_purge_tick(ym_heap_t* heap)
{
	if (++heap->purge_tick % YM_PURGE_INTERVAL != 0)
		return;

	uint64_t now = ym_os_now_coarse_nanoseconds();
	if (now - heap->purge_checked_at < YM_PURGE_CHECK_INTERVAL)
		return;

	heap->purge_checked_at = now;
	ym_heap_purge(heap, now, 0);
}

/* Malloc slow path for strategy A (section 5.3): collect and refill the
 * active list, watch slabs that stay full, else take a new slab. Owner
 * thread only. */
YM_COLD YM_NOINLINE void* ym_heap_allocate_slow(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);
	assert(heap != &ym_empty_heap);
	assert(class_index < YM_CLASS_LIMIT);

	heap_purge_tick(heap);

	ym_heap_flush_remote(heap);
	ym_heap_drain_notified(heap);

	const ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
	ym_class_queue_t* queue = &heap->queues[class_index];

	ym_slab_t* slab = queue->active;
	while (slab != NULL)
	{
		ym_slab_t* next_slab = slab->next;
		if (!ym_slab_collect(slab))
			ym_slab_refill(slab, descriptor->constructor, descriptor->constructed_size);
		if (slab->free != NULL)
		{
			if (slab != queue->active)
			{
				ym_heap_queue_remove(heap, &queue->active, slab, class_index);
				ym_heap_queue_push_front(heap, &queue->active, slab, class_index);
			}
			return ym_slab_pop(slab);
		}
		if (ym_slab_try_watch(slab))
		{
			ym_heap_queue_remove(heap, &queue->active, slab, class_index);
			slab->in_full = 1;
			ym_heap_queue_push_front(heap, &queue->full, slab, class_index);
		}
		slab = next_slab;
	}

	slab = ym_heap_new_slab(heap, class_index);
	if (slab == NULL)
		return NULL;
	ym_slab_refill(slab, descriptor->constructor, descriptor->constructed_size);
	return ym_slab_pop(slab);
}

/* Owner free slow path (section 5.4): unwatch full slabs that got a local
 * free back, and retire slabs that are empty and safe to retire. Owner
 * thread only. */
YM_COLD YM_NOINLINE void ym_heap_free_local_slow(ym_heap_t* heap, ym_slab_t* slab)
{
	assert(heap != NULL);
	assert(slab != NULL);

	if (slab->in_full)
	{
		ym_heap_queue_remove(heap, &heap->queues[slab->class_index].full, slab, slab->class_index);
		slab->in_full = 0;
		ym_slab_unwatch(slab);
		ym_heap_queue_push_front(heap, &heap->queues[slab->class_index].active, slab, slab->class_index);
	}

	if (slab->used != 0)
		return;

	ym_class_queue_t* queue = &heap->queues[slab->class_index];
	if (queue->active == slab && slab->next == NULL)
		return;
	if (!ym_slab_can_retire(slab))
		return;

	ym_heap_retire_slab(heap, slab);
	/* Purge checks count retirements, not frees: a free that only empties
	 * the last slab of its class must stay cheap. The slab above is back in
	 * its segment's free mask, so a purge may release its segment; nothing
	 * below touches the slab again. */
	heap_purge_tick(heap);
}

/* Aborts with a clear message for the strategies session 2 adds (section 8). */
static YM_COLD YM_NOINLINE void heap_strategy_unsupported(void)
{
	ssize_t written = write(STDERR_FILENO, "ymalloc: strategy not implemented\n", 34);
	(void)written;
	abort();
}

/* Tells the owning heap about a remote free into a watched slab
 * (section 6.3): pushes the slab onto heap->notified_slabs. The state stays
 * the sticky NOTIFIED until the owner's drain clears it. Any thread. */
static void heap_notify_owner(ym_slab_t* slab)
{
	/* acquire: pairs with the release store in ym_slab_initialize */
	ym_heap_t* owner = ym_atomic_load_acquire(&slab->owner);
	ym_slab_t* head = ym_atomic_load_relaxed(&owner->notified_slabs);
	for (;;)
	{
		slab->notify_next = head;
		/* acq_rel: the release side pairs with the acquire exchange in
		 * ym_heap_drain_notified, and the acquire side reads the head the
		 * previous pusher's CAS wrote, chaining every pusher into the
		 * owner's walk so notify_next writes deeper in the stack are
		 * ordered before the owner reads them. */
		if (ym_atomic_cas_weak_acq_rel(&owner->notified_slabs, &head, slab))
			break;
	}
	/* ABA cannot happen because a slab is pushed at most once per watch cycle
	 * and the owner drains before it can watch again (DESIGN 6.3). */
}

/* Flushes one remote batch entry (section 6.2): pushes the chain onto the
 * slab's remote list, notifies the owner when the push reached a watched
 * slab, and clears the entry. Any thread; entries belong to one heap. */
static void heap_remote_batch_flush(ym_heap_t* heap, ym_remote_batch_t* batch)
{
	if (batch->slab == NULL)
		return;
	if (ym_slab_remote_push(batch->slab, batch->first, batch->last, batch->count))
		heap_notify_owner(batch->slab);
	batch->slab = NULL;
	batch->first = NULL;
	batch->last = NULL;
	batch->count = 0;
	assert(heap->remote_cache.pending_batches > 0);
	heap->remote_cache.pending_batches--;
}

#ifndef NDEBUG
/* Debug: number of non-empty batch entries; must equal pending_batches. */
static unsigned heap_open_batch_count(const ym_heap_t* heap)
{
	unsigned count = 0;
	for (unsigned index = 0; index < YM_REMOTE_BATCH_COUNT; index++)
	{
		if (heap->remote_cache.batches[index].slab != NULL)
			count++;
	}
	return count;
}
#endif

/* Remote free entry point (section 6.1): batches the block in the freeing
 * thread's remote cache (section 6.2) and flushes the entry when it reaches
 * the batch limit or belongs to another slab. Any thread. */
void ym_heap_free_remote(ym_heap_t* heap, ym_slab_t* slab, void* pointer)
{
	switch (slab->strategy)
	{
	case YM_STRATEGY_A:
	{
		ym_block_t* block = pointer;
		if (heap == &ym_empty_heap)
		{
			ym_block_set_next(slab, block, NULL);
			if (ym_slab_remote_push(slab, block, block, 1))
				heap_notify_owner(slab);
			return;
		}
		ym_remote_batch_t* batch = &heap->remote_cache.batches[((uintptr_t)slab >> 7) % YM_REMOTE_BATCH_COUNT];
		if (batch->slab != slab)
		{
			heap_remote_batch_flush(heap, batch);
			/* the entry becomes non-empty for this slab (flush left it empty) */
			heap->remote_cache.pending_batches++;
			batch->slab = slab;
			batch->last = block;
			batch->first = NULL;
		}
		ym_block_set_next(slab, block, batch->first);
		batch->first = block;
		batch->count++;
		if (batch->count >= YM_REMOTE_BATCH_LIMIT)
			heap_remote_batch_flush(heap, batch);
		return;
	}
	case YM_KIND_LARGE:
		/* Large regions have no heap (owner is NULL), so ym_free's owner
		 * test fails and the call lands here; release the whole region. */
		ym_large_free(ym_segment_of_slab(slab));
		return;
	default:
		heap_strategy_unsupported();
	}
}

/* Flushes every open remote batch of the heap (section 6.2). Runs on every
 * malloc slow path, on thread exit and from ym_thread_flush(). */
void ym_heap_flush_remote(ym_heap_t* heap)
{
	if (heap == &ym_empty_heap)
		return;
	if (heap->remote_cache.pending_batches == 0)
	{
#ifndef NDEBUG
		assert(heap_open_batch_count(heap) == 0);
#endif
		return;
	}
	for (unsigned index = 0; index < YM_REMOTE_BATCH_COUNT; index++)
		heap_remote_batch_flush(heap, &heap->remote_cache.batches[index]);
#ifndef NDEBUG
	assert(heap_open_batch_count(heap) == 0);
#endif
	assert(heap->remote_cache.pending_batches == 0);
}
