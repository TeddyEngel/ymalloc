#include "slab_cache.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "slab.h"

#define SIZE_THRESHOLD_XL    512
#define SIZE_THRESHOLD_LARGE 256
#define SIZE_THRESHOLD_MED   64
#define SIZE_THRESHOLD_SMALL 32

#define PAGES_XL    16
#define PAGES_LARGE 8
#define PAGES_MED   4
#define PAGES_SMALL 2
#define PAGES_MIN   1

#define BATCH_LARGE 8
#define BATCH_SMALL 4

static void destroy_slab_list(slab_cache_t* slab_cache, slab_t** list);
static void move_slab_between_lists(slab_t* slab, slab_t** source_list, slab_t** target_list);

static size_t get_pages_count(size_t object_size)
{
	if (object_size > SIZE_THRESHOLD_XL)
		return PAGES_XL;
	if (object_size > SIZE_THRESHOLD_LARGE)
		return PAGES_LARGE;
	if (object_size > SIZE_THRESHOLD_MED)
		return PAGES_MED;
	if (object_size > SIZE_THRESHOLD_SMALL)
		return PAGES_SMALL;
	return PAGES_MIN;
}

static unsigned int slab_cache_size(slab_cache_t* slab_cache)
{
	assert(slab_cache != NULL);

	return sizeof(slab_cache_t) + strlen(slab_cache->name) + 1;
}

slab_cache_t* slab_cache_create(const char* name, size_t page_size, size_t object_size, unsigned int align, void (*constructor)(void*, size_t), void (*destructor)(void*, size_t))
{
	assert(name != NULL);
	assert(!(destructor != NULL && constructor == NULL));

	// Slab sizes must be a multiple of the real system page size, otherwise
	// munmap of a slab unmaps neighbouring slabs. Round a smaller requested
	// page size up to the system page size.
	size_t system_page_size = (size_t)sysconf(_SC_PAGESIZE);
	if (page_size < system_page_size)
		page_size = system_page_size;

	size_t name_length = strlen(name);
	slab_cache_t* slab_cache = mmap(NULL, sizeof(slab_cache_t) + name_length + 1, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (slab_cache == MAP_FAILED)
		return NULL;

	slab_cache->name = (char*)slab_cache + sizeof(slab_cache_t);
	memcpy(slab_cache->name, name, name_length + 1);

	slab_cache->page_size = page_size;
	slab_cache->slab_size = page_size * get_pages_count(object_size);

	slab_cache->object_size = object_size;

	slab_cache->align = align;
	slab_cache->constructor = constructor;
	slab_cache->destructor = destructor;

	slab_cache->total_chunks = slab_count_total_chunks(slab_cache->slab_size, slab_cache->object_size, align);

	slab_cache->empty_slabs = NULL;
	slab_cache->partial_slabs = NULL;
	slab_cache->full_slabs = NULL;

	// Pre-alloc one slab
	slab_cache_grow(slab_cache);

	return slab_cache;
}

void slab_cache_destroy(slab_cache_t* slab_cache)
{
	assert(slab_cache != NULL);

	destroy_slab_list(slab_cache, &slab_cache->empty_slabs);
	destroy_slab_list(slab_cache, &slab_cache->partial_slabs);
	destroy_slab_list(slab_cache, &slab_cache->full_slabs);

	munmap(slab_cache, slab_cache_size(slab_cache));
}

slab_t* slab_find_first_slab_with_free_chunk(slab_cache_t* slab_cache)
{
	assert(slab_cache != NULL);

	if (slab_cache->partial_slabs != NULL)
		return slab_cache->partial_slabs;
	return slab_cache->empty_slabs;
}

void* slab_cache_alloc(slab_cache_t* slab_cache)
{
	assert(slab_cache != NULL);

	slab_t* slab = slab_find_first_slab_with_free_chunk(slab_cache);

	if (slab == NULL)
	{
		if (slab_cache_grow(slab_cache) == -1) // Couldn't grow the slab
			return NULL;
	}
		
	// After growing, we are (almost) guaranteed to find a slab
	slab = slab_find_first_slab_with_free_chunk(slab_cache);
	if (slab == NULL)
		return NULL; // We probably had a system error - no memory left etc

	int idx = slab->free_index;
	if (idx == -1)
		return NULL; // Shouldn't happen
	slab->free_index = slab->bufctl[idx];
	void* object = get_slab_object_at_index(slab, idx); 
	
	// Update ref count and move slab around
	slab->refcnt++;
	if (slab->refcnt == 1)
		move_slab_between_lists(slab, &slab_cache->empty_slabs, &slab_cache->partial_slabs);
	else if (slab->refcnt == slab_cache->total_chunks)
		move_slab_between_lists(slab, &slab_cache->partial_slabs, &slab_cache->full_slabs);
	return object;
}

void slab_cache_free(slab_cache_t* slab_cache, void* buffer)
{
	assert(slab_cache != NULL);
	assert(buffer != NULL);

	slab_t* slab = (slab_t*)((uintptr_t)buffer & ~(slab_cache->slab_size - 1));

	int idx = get_slab_index_of_object(slab, buffer);
	slab->bufctl[idx] = slab->free_index;
	slab->free_index = idx;

	// Update ref count and move slab around
	slab->refcnt--;
	if (slab->refcnt == 0)
		move_slab_between_lists(slab, &slab_cache->partial_slabs, &slab_cache->empty_slabs);
	else if (slab->refcnt == slab_cache->total_chunks - 1)
		move_slab_between_lists(slab, &slab_cache->full_slabs, &slab_cache->partial_slabs);
}

static int get_batch_count(size_t object_size)
{
	if (object_size > SIZE_THRESHOLD_MED)
		return BATCH_LARGE;
	return BATCH_SMALL;
}

int slab_cache_grow(slab_cache_t* slab_cache)
{
	assert(slab_cache != NULL);

	int batch_count = get_batch_count(slab_cache->object_size);
	slab_t* new_slabs[BATCH_LARGE];
	int created = slab_create_batch(slab_cache->slab_size, slab_cache->total_chunks, slab_cache->object_size, slab_cache->align, slab_cache->constructor, batch_count, new_slabs);

	if (created == 0)
		return -1;

	for (int i = 0; i < created; i++)
	{
		slab_t* new_slab = new_slabs[i];
		new_slab->next = slab_cache->empty_slabs;
		if (slab_cache->empty_slabs != NULL)
			slab_cache->empty_slabs->previous = new_slab;
		slab_cache->empty_slabs = new_slab;
	}

	return 0;
}

// Invoked by the system when it needs memory back
void slab_cache_reap(slab_cache_t* slab_cache)
{
	assert(slab_cache != NULL);

	destroy_slab_list(slab_cache, &slab_cache->empty_slabs);
}

static void destroy_slab_list(slab_cache_t* slab_cache, slab_t** list)
{
	slab_t* slab = *list;

	while (slab != NULL)
	{
		slab_t* next = slab->next;
		slab_destroy(slab, slab_cache->slab_size, slab_cache->total_chunks, slab_cache->object_size, slab_cache->destructor);
		slab = next;
	}
	*list = NULL;
}

static void move_slab_between_lists(slab_t* slab, slab_t** source_list, slab_t** target_list)
{
	assert(slab != NULL);
	assert(source_list != NULL);
	assert(target_list != NULL);

	slab_t* previous_slab = slab->previous;
	slab_t* next_slab = slab->next;
		
	if (previous_slab != NULL)
		previous_slab->next = next_slab;
	else
		*source_list = next_slab;
	if (next_slab != NULL)
		next_slab->previous = previous_slab;

	slab->previous = NULL;
	slab->next = *target_list;
	if (*target_list != NULL)
		(*target_list)->previous = slab;
	*target_list = slab;
}
