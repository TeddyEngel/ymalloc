#ifndef SLAB_CACHE_H
#define SLAB_CACHE_H

#include <unistd.h>

typedef struct slab_s slab_t;

typedef struct slab_cache_s 
{
	char* name;
	size_t page_size;
	size_t slab_size;
	size_t object_size;
	unsigned int align;
	void (*constructor)(void*, size_t);
	void (*destructor)(void*, size_t);

	int total_chunks;

	slab_t* empty_slabs;
	slab_t* partial_slabs;
	slab_t* full_slabs;
} slab_cache_t;

/*
** Cache Handling
*/
slab_cache_t* slab_cache_create(const char* name, size_t page_size, size_t object_size, unsigned int align, void (*constructor)(void*, size_t), void (*destructor)(void*, size_t));
void slab_cache_destroy(slab_cache_t* slab_cache);

// Front-end
void* slab_cache_alloc(slab_cache_t* slab_cache);
void slab_cache_free(slab_cache_t* slab_cache, void* buffer);

// Back-end
int slab_cache_grow(slab_cache_t* slab_cache);
void slab_cache_reap(slab_cache_t* slab_cache);

#endif
