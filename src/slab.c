#include "slab.h"

#include <assert.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

static void* align_ptr(void* ptr, size_t align)
{
	uintptr_t addr = (uintptr_t)ptr;
	uintptr_t aligned = (addr + align - 1) & ~(align - 1);

	return (void*)aligned;
}

slab_t* slab_create(size_t slab_size, unsigned int total_chunks, size_t object_size, int align, void (*constructor)(void*, size_t))
{
	slab_t* new_slab;
	long page_size = sysconf(_SC_PAGESIZE);

	if (slab_size == (size_t)page_size)
	{
		new_slab = mmap(NULL, slab_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (new_slab == MAP_FAILED)
			return NULL;
	}
	else
	{
		void* mem = mmap(NULL, slab_size * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (mem == MAP_FAILED)
			return NULL;

		uintptr_t addr = (uintptr_t)mem;
		uintptr_t aligned_addr = (addr + slab_size - 1) & ~(slab_size - 1);
		
		size_t leading = aligned_addr - addr;
		size_t trailing = slab_size - leading;
		
		if (leading > 0)
			munmap(mem, leading);
		if (trailing > 0)
			munmap((void*)(aligned_addr + slab_size), trailing);

		new_slab = (slab_t*)aligned_addr;
	}

	new_slab->bufctl = (int*)(((char*)new_slab) + sizeof(slab_t));
	slab_construct(new_slab, total_chunks, object_size, align, constructor);

	return new_slab;
}

int slab_create_batch(size_t slab_size, unsigned int total_chunks, size_t object_size, int align, void (*constructor)(void*, size_t), int count, slab_t** out_slabs)
{
	if (count <= 0)
		return 0;

	size_t total_size = slab_size * (count + 1);
	void* mem = mmap(NULL, total_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED)
		return 0;

	uintptr_t addr = (uintptr_t)mem;
	uintptr_t aligned_addr = (addr + slab_size - 1) & ~(slab_size - 1);

	size_t leading = aligned_addr - addr;
	if (leading > 0)
		munmap(mem, leading);

	size_t used = slab_size * count;
	size_t trailing = total_size - leading - used;
	if (trailing > 0)
		munmap((void*)(aligned_addr + used), trailing);

	for (int i = 0; i < count; i++)
	{
		slab_t* slab = (slab_t*)(aligned_addr + i * slab_size);
		slab->bufctl = (int*)(((char*)slab) + sizeof(slab_t));
		slab_construct(slab, total_chunks, object_size, align, constructor);
		out_slabs[i] = slab;
	}

	return count;
}

void slab_destroy(slab_t* slab, size_t page_size, unsigned int total_chunks, size_t object_size, void (*destructor)(void*, size_t))
{
	assert(slab != NULL);

	slab_destruct(slab, total_chunks, object_size, destructor);

	munmap(slab, page_size);
}

void slab_construct(slab_t* slab, unsigned int total_chunks, size_t object_size, int align, void (*constructor)(void*, size_t))
{
	assert(slab != NULL);

	slab->refcnt = 0;
	slab->next = NULL;
	slab->previous = NULL;
	slab->free_index = -1;
	slab->object_base = (char*)slab + sizeof(slab_t) + (total_chunks * sizeof(int));
	slab->aligned_object_size = object_size;
	if (align != 0)
	{
		slab->object_base = align_ptr(slab->object_base, align);
		slab->aligned_object_size = ((object_size + align - 1) / align) * align;
	}

	if (total_chunks > 0)
		slab->free_index = 0;

	int prev_idx = -1;
	char* current_object = slab->object_base;

	for (unsigned int i = 0; i < total_chunks; i++)
	{
		if (constructor)
			constructor((void*)current_object, object_size);

		if (prev_idx != -1)
			slab->bufctl[prev_idx] = i;

		current_object += slab->aligned_object_size;
		prev_idx = i;
	}
	if (prev_idx != -1)
		slab->bufctl[prev_idx] = -1;
}

void slab_destruct(slab_t* slab, unsigned int total_chunks, size_t object_size, void (*destructor)(void*, size_t))
{
	assert(slab != NULL);

	char* current_object = slab->object_base;

	for (unsigned int i = 0; i < total_chunks; i++)
	{
		if (destructor)
			destructor(current_object, object_size);

		current_object += slab->aligned_object_size;
	}

	slab->free_index = -1;
	slab->refcnt = 0;
	slab->next = NULL;
	slab->previous = NULL;
}

unsigned int slab_count_total_chunks(size_t page_size, size_t object_size, int align)
{
	size_t header = sizeof(slab_t);
	size_t available = 0;

	if (align != 0)
	{
		size_t first_object_offset = ((header + align - 1) / align) * align;
		available = page_size - first_object_offset;

		object_size = ((object_size + align - 1) / align) * align;
	}
	else
		available = page_size - header;
	return available / (object_size + sizeof(int));
}

void* get_slab_object_at_index(slab_t* slab, int idx)
{
	return slab->object_base + (slab->aligned_object_size * idx);
}

int get_slab_index_of_object(slab_t* slab, void* object)
{
	return ((char*)object - slab->object_base) / slab->aligned_object_size;
}
