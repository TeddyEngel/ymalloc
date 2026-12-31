#include "cache.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "heap.h"
#include "platform/lock.h"
#include "segment.h"
#include "size_class.h"
#include "ym_common.h"
#include "ym_slab.h"
#include "ymalloc.h"

/* Fixed-size caches on top of the heap (docs/DESIGN.md section 9). The
 * cache descriptors live in ym_class_descriptors (heap.c); this file owns
 * the ym_cache_t structs and the lock guarding the descriptor table. */

#define YM_CACHE_NAME_MAXIMUM 31
#define YM_CACHE_ALIGNMENT_MAXIMUM 4096
#define YM_CACHE_FOOTPRINT_MAXIMUM 8192

static struct ym_cache_s caches[YM_CACHE_LIMIT];
static ym_lock_t cache_lock = YM_LOCK_INITIALIZER;

static size_t cache_round_up(size_t value, size_t alignment)
{
	return (value + alignment - 1) & ~(alignment - 1);
}

ym_cache_t* ym_cache_create(const char* name, size_t object_size, size_t align,
	void (*constructor)(void*, size_t), void (*destructor)(void*, size_t))
{
	ym_heap_library_initialize();

	if (name == NULL)
		return NULL;
	if (object_size == 0)
		return NULL;
	if (align != 0 && (align > YM_CACHE_ALIGNMENT_MAXIMUM || (align & (align - 1)) != 0))
		return NULL;
	if (align < 8)
		align = 8;

	size_t link_offset;
	size_t footprint;
	if (constructor != NULL)
	{
		link_offset = cache_round_up(object_size, 8);
		footprint = cache_round_up(link_offset + 8, align);
	}
	else
	{
		link_offset = 0;
		footprint = cache_round_up(object_size < 8 ? 8 : object_size, align);
	}
	if (footprint > YM_CACHE_FOOTPRINT_MAXIMUM)
		return NULL;

	ym_lock_acquire(&cache_lock);
	unsigned class_index = 0;
	int slot_found = 0;
	for (unsigned index = YM_CACHE_CLASS_FIRST; index < YM_CLASS_LIMIT; index++)
	{
		if (ym_class_descriptors[index].in_use == 0)
		{
			class_index = index;
			slot_found = 1;
			break;
		}
	}
	if (slot_found)
	{
		ym_class_descriptor_t* descriptor = &ym_class_descriptors[class_index];
		descriptor->object_size = (uint32_t)footprint;
		descriptor->link_offset = (uint32_t)link_offset;
		descriptor->constructed_size = (uint32_t)object_size;
		descriptor->strategy = YM_STRATEGY_A;
		descriptor->in_use = 1;
		descriptor->span_slabs = 1; /* caches take single slabs */
		descriptor->constructor = constructor;
		descriptor->destructor = destructor;
	}
	ym_lock_release(&cache_lock);

	if (!slot_found)
		return NULL;

	struct ym_cache_s* cache = &caches[class_index - YM_CACHE_CLASS_FIRST];
	cache->class_index = class_index;
	cache->object_size = object_size;
	size_t name_length = 0;
	while (name_length < YM_CACHE_NAME_MAXIMUM && name[name_length] != '\0')
	{
		cache->name[name_length] = name[name_length];
		name_length++;
	}
	cache->name[name_length] = '\0';
	return cache;
}

void ym_cache_destroy(ym_cache_t* cache)
{
	if (cache == NULL)
		return;

	ym_cache_reap(cache);

	ym_lock_acquire(&cache_lock);
	ym_class_descriptors[cache->class_index].in_use = 0;
	ym_lock_release(&cache_lock);
}

static YM_COLD YM_NOINLINE void* cache_alloc_bind_slow(ym_cache_t* cache);

/* Binds a heap for the calling thread, then allocates. Cold: runs once per thread. */
static YM_COLD YM_NOINLINE void* cache_alloc_bind_slow(ym_cache_t* cache)
{
	ym_heap_t* heap = ym_heap_bind();
	if (heap == NULL)
		return NULL;
	return ym_cache_alloc(cache);
}

YM_HOT void* ym_cache_alloc(ym_cache_t* cache)
{
	if (YM_UNLIKELY(cache == NULL))
		return NULL;

	ym_heap_t* heap = ym_heap_thread();
	if (YM_UNLIKELY(heap == &ym_empty_heap))
		return cache_alloc_bind_slow(cache);

	unsigned class_index = cache->class_index;
	ym_slab_t* slab = heap->queues[class_index].active;
	if (YM_LIKELY(slab != NULL))
	{
		void* object = ym_slab_pop(slab);
		if (YM_LIKELY(object != NULL))
			return object;
	}
	return ym_heap_allocate_slow(heap, class_index);
}

YM_HOT void ym_cache_free(ym_cache_t* cache, void* object)
{
	if (cache == NULL || object == NULL)
		return;

	ym_segment_t* segment = ym_segment_of(object);
	ym_slab_t* slab = ym_slab_of(segment, object);
	assert(slab->class_index == cache->class_index);

	ym_heap_t* heap = ym_heap_thread();
	/* relaxed: owner is written once with a release store before any pointer into the slab escapes (DESIGN 5.2) */
	if (ym_atomic_load_relaxed(&slab->owner) == heap)
	{
		ym_slab_push_local(slab, object); /* honours link_offset and decrements used */
		if (slab->used == 0 || slab->in_full)
			ym_heap_free_local_slow(heap, slab);
		return;
	}
	ym_heap_free_remote(heap, slab, object);
}

/* Collects and retires every empty slab of one class list that is safe to
 * retire, even the last one (unlike the free slow path, which keeps it). */
static void cache_reap_list(ym_heap_t* heap, ym_slab_t** list)
{
	ym_slab_t* slab = *list;
	while (slab != NULL)
	{
		ym_slab_t* next_slab = slab->next;
		ym_slab_collect(slab);
		if (slab->used == 0 && ym_slab_can_retire(slab))
			ym_heap_retire_slab(heap, slab);
		else
			ym_heap_unfull_if_free(heap, slab);
		slab = next_slab;
	}
}

void ym_cache_reap(ym_cache_t* cache)
{
	if (cache == NULL)
		return;

	ym_heap_t* heap = ym_heap_thread();
	if (heap == &ym_empty_heap)
		return;

	ym_heap_drain_notified(heap);

	unsigned class_index = cache->class_index;
	cache_reap_list(heap, &heap->queues[class_index].active);
	cache_reap_list(heap, &heap->queues[class_index].full);
}

const char* ym_cache_name(const ym_cache_t* cache)
{
	if (cache == NULL)
		return NULL;
	return cache->name;
}