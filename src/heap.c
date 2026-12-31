/* Feature macros before any system header: pthread_once and the POSIX
 * declarations it needs are hidden under strict -std=c11 otherwise. */
#define _DARWIN_C_SOURCE 1
#define _DEFAULT_SOURCE 1

#include "heap.h"

#include <assert.h>
#include <pthread.h>

#include "platform/os.h"
#include "segment.h"
#include "size_class.h"
#include "ym_slab.h"

/* Heap data structures and owner-thread helpers (docs/DESIGN.md section 4).
 *
 * The malloc and free entry points, the thread binding and the remote free
 * path land in later tasks; everything here is owner-thread only unless a
 * comment says otherwise. Nothing in this file allocates: all memory comes
 * from the platform layer. */

/* Class descriptors (section 4.3). Small-class entries are filled by
 * ym_heap_library_initialize; cache entries are filled by ym_cache_create
 * in a later task. */
ym_class_descriptor_t ym_class_descriptors[YM_CLASS_LIMIT];

/* Read-only fallback slab (section 4.1): all zero, so free is NULL,
 * reserved is 0 and owner is NULL. Static storage guarantees the zeros. */
ym_slab_t ym_empty_slab;

/* Read-only fallback heap (section 4.1). Zero except for direct[], which
 * ym_heap_library_initialize fills with &ym_empty_slab; the heap is only
 * valid after that call has run. */
ym_heap_t ym_empty_heap;

/* Rounded-up size of a heap allocation: one or more OS pages. */
static size_t heap_memory_size(void)
{
	size_t page_size = ym_os_page_size();
	return (sizeof(ym_heap_t) + page_size - 1) & ~(page_size - 1);
}

static pthread_once_t library_initialize_once = PTHREAD_ONCE_INIT;

/* Fills the small-class descriptors and the direct entries of
 * ym_empty_heap. Runs exactly once, under pthread_once. */
static void library_initialize_body(void)
{
	for (unsigned class_index = 0; class_index < YM_SMALL_CLASS_COUNT; class_index++)
	{
		uint32_t class_size = (uint32_t)ym_size_class_size(class_index);
		ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
		descriptor->object_size = class_size;
		descriptor->link_offset = 0;
		descriptor->constructed_size = class_size;
		descriptor->strategy = YM_STRATEGY_A;
		descriptor->in_use = 1;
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

	ym_os_release(heap, heap_memory_size());
}

/* Direct-table maintenance (section 4.2). No-op for classes above the
 * direct limit and for cache classes, which have no direct entries. */
void ym_heap_update_direct(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);

	if (class_index >= YM_SMALL_CLASS_COUNT)
		return;
	if (ym_size_class_size(class_index) > (size_t)YM_DIRECT_SIZE_MAXIMUM)
		return;

	ym_slab_t* active = heap->queues[class_index].active;
	if (active == NULL)
		active = &ym_empty_slab;

	for (unsigned index = 0; index < YM_DIRECT_COUNT; index++)
	{
		if ((unsigned)ym_direct_class[index] == class_index)
			heap->direct[index] = active;
	}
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

/* Returns a segment with at least one free slab, trying the segment
 * remembered from the last acquisition first, then walking the heap's
 * segment list. Creates a new segment and links it at the front when none
 * has a free slab (section 4.5). NULL on failure. Owner thread only. */
static ym_segment_t* heap_segment_with_free_slab(ym_heap_t* heap)
{
	ym_segment_t* segment = heap->last_segment_with_free_slab;
	if (segment != NULL && segment->free_slab_count > 0)
		return segment;

	for (segment = heap->segments; segment != NULL; segment = segment->next)
	{
		if (segment->free_slab_count > 0)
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

/* Takes a slab from a segment, initialises it from the class descriptor
 * with owner = heap and pushes it at the front of the class's active list
 * (section 4.5). Returns the slab, or NULL when the OS refuses memory. */
ym_slab_t* ym_heap_new_slab(ym_heap_t* heap, unsigned class_index)
{
	assert(heap != NULL);
	assert(heap != &ym_empty_heap);
	assert(class_index < YM_CLASS_LIMIT);

	ym_segment_t* segment = heap_segment_with_free_slab(heap);
	if (segment == NULL)
		return NULL;

	ym_slab_t* slab = ym_segment_take_slab(segment);
	if (slab == NULL)
		return NULL;

	const ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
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

	ym_segment_return_slab(slab);
}