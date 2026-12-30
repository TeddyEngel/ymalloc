#ifndef SLAB_H
#define SLAB_H

#include <unistd.h>

typedef struct slab_s
{
	char* object_base;
	size_t aligned_object_size;
	int refcnt;
	struct slab_s* next;
	struct slab_s* previous;
	int free_index;
	int *bufctl;
} slab_t;

slab_t* slab_create(size_t page_size, unsigned int total_chunks, size_t object_size, int align, void (*constructor)(void*, size_t));
int slab_create_batch(size_t slab_size, unsigned int total_chunks, size_t object_size, int align, void (*constructor)(void*, size_t), int count, slab_t** out_slabs);
void slab_destroy(slab_t* slab, size_t page_size, unsigned int total_chunks, size_t object_size, void (*destructor)(void*, size_t));

void slab_construct(slab_t* slab, unsigned int total_chunks, size_t object_size, int align, void (*constructor)(void*, size_t));
void slab_destruct(slab_t* slab, unsigned int total_chunks, size_t object_size, void (*destructor)(void*, size_t));

unsigned int slab_count_total_chunks(size_t page_size, size_t object_size, int align);

void* get_slab_object_at_index(slab_t* slab, int idx);
int get_slab_index_of_object(slab_t* slab, void* object);

#endif
