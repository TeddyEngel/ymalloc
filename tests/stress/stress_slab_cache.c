#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "slab_cache.h"

#define STRESS_CACHE_COUNT 4
#define STRESS_MAX_LIVE_OBJECTS 4096
#define STRESS_DEFAULT_OPERATION_COUNT 2000000
#define STRESS_OVERLAP_CHECK_INTERVAL 65536

/* Caches are created with this alignment and the overlap check verifies every
 * live pointer honours it. With align 0 the imported allocator places objects
 * at slab + sizeof(slab_t) + total_chunks * sizeof(int), which is only
 * 4-byte aligned for an odd chunk count, so the caches request 8. */
#define STRESS_OBJECT_ALIGNMENT 8

#define STRESS_NO_CORRUPTION ((size_t)-1)

static const size_t stress_object_sizes[STRESS_CACHE_COUNT] = { 16, 64, 256, 1024 };
static const char* const stress_cache_names[STRESS_CACHE_COUNT] =
{
	"stress_16",
	"stress_64",
	"stress_256",
	"stress_1024"
};

typedef struct stress_cache_s
{
	size_t object_size;
	slab_cache_t* cache;
	void* live_objects[STRESS_MAX_LIVE_OBJECTS];
	uint64_t sequence_numbers[STRESS_MAX_LIVE_OBJECTS];
	size_t live_count;
	uint64_t next_sequence_number;
} stress_cache_t;

static uint64_t stress_random_state = 0x9E3779B97F4A7C15ULL;

static uint64_t stress_next_random(void)
{
	stress_random_state ^= stress_random_state >> 12;
	stress_random_state ^= stress_random_state << 25;
	stress_random_state ^= stress_random_state >> 27;
	return stress_random_state * 0x2545F4914F6CDD1DULL;
}

static uint8_t stress_pattern_byte(size_t cache_index, uint64_t sequence_number, size_t offset)
{
	uint64_t mixed = sequence_number;
	mixed ^= (uint64_t)cache_index * 0x9E3779B97F4A7C15ULL;
	mixed ^= (uint64_t)offset * 0xC2B2AE3D27D4EB4FULL;
	mixed *= 0x2545F4914F6CDD1DULL;
	mixed ^= mixed >> 29;
	return (uint8_t)mixed;
}

static void stress_fill_object(void* object, size_t object_size, size_t cache_index, uint64_t sequence_number)
{
	unsigned char* bytes = (unsigned char*)object;
	for (size_t offset = 0; offset < object_size; offset++)
		bytes[offset] = stress_pattern_byte(cache_index, sequence_number, offset);
}

/* Returns STRESS_NO_CORRUPTION when every byte still matches the pattern, otherwise the offset of the first mismatching byte. */
static size_t stress_first_corrupted_offset(const void* object, size_t object_size, size_t cache_index, uint64_t sequence_number)
{
	const unsigned char* bytes = (const unsigned char*)object;
	for (size_t offset = 0; offset < object_size; offset++)
	{
		if (bytes[offset] != stress_pattern_byte(cache_index, sequence_number, offset))
			return offset;
	}
	return STRESS_NO_CORRUPTION;
}

static int stress_allocate_object(stress_cache_t* stress_cache, size_t cache_index)
{
	if (stress_cache->live_count == STRESS_MAX_LIVE_OBJECTS)
		return 1;

	void* object = slab_cache_alloc(stress_cache->cache);
	if (object == NULL)
	{
		fprintf(stderr, "stress_slab_cache: allocation failed in cache %s\n", stress_cache_names[cache_index]);
		return 0;
	}

	uint64_t sequence_number = stress_cache->next_sequence_number++;
	stress_fill_object(object, stress_cache->object_size, cache_index, sequence_number);
	stress_cache->live_objects[stress_cache->live_count] = object;
	stress_cache->sequence_numbers[stress_cache->live_count] = sequence_number;
	stress_cache->live_count++;
	return 1;
}

static int stress_free_object(stress_cache_t* stress_cache, size_t cache_index)
{
	if (stress_cache->live_count == 0)
		return 1;

	size_t slot = (size_t)(stress_next_random() % stress_cache->live_count);
	void* object = stress_cache->live_objects[slot];
	uint64_t sequence_number = stress_cache->sequence_numbers[slot];

	size_t corruption_offset = stress_first_corrupted_offset(object, stress_cache->object_size, cache_index, sequence_number);
	if (corruption_offset != STRESS_NO_CORRUPTION)
	{
		fprintf(stderr, "stress_slab_cache: corruption: cache %s object %p sequence %" PRIu64 " first bad byte at offset %zu\n",
			stress_cache_names[cache_index], object, sequence_number, corruption_offset);
		return 0;
	}

	stress_cache->live_objects[slot] = stress_cache->live_objects[stress_cache->live_count - 1];
	stress_cache->sequence_numbers[slot] = stress_cache->sequence_numbers[stress_cache->live_count - 1];
	stress_cache->live_count--;

	slab_cache_free(stress_cache->cache, object);
	return 1;
}

/* Verifies that all live pointers inside each cache are distinct and aligned to STRESS_OBJECT_ALIGNMENT. */
static int stress_check_no_overlaps(const stress_cache_t* caches, size_t cache_count)
{
	for (size_t cache_index = 0; cache_index < cache_count; cache_index++)
	{
		const stress_cache_t* stress_cache = &caches[cache_index];
		for (size_t first_index = 0; first_index < stress_cache->live_count; first_index++)
		{
			void* pointer = stress_cache->live_objects[first_index];
			if (((uintptr_t)pointer % STRESS_OBJECT_ALIGNMENT) != 0)
			{
				fprintf(stderr, "stress_slab_cache: overlap check: unaligned pointer %p in cache %s\n",
					pointer, stress_cache_names[cache_index]);
				return 0;
			}
			for (size_t second_index = first_index + 1; second_index < stress_cache->live_count; second_index++)
			{
				if (pointer == stress_cache->live_objects[second_index])
				{
					fprintf(stderr, "stress_slab_cache: overlap check: duplicate pointer %p in cache %s\n",
						pointer, stress_cache_names[cache_index]);
					return 0;
				}
			}
		}
	}
	return 1;
}

static int stress_create_caches(stress_cache_t* caches, size_t cache_count)
{
	for (size_t cache_index = 0; cache_index < cache_count; cache_index++)
	{
		stress_cache_t* stress_cache = &caches[cache_index];
		stress_cache->object_size = stress_object_sizes[cache_index];
		stress_cache->cache = slab_cache_create(stress_cache_names[cache_index],
			(size_t)sysconf(_SC_PAGESIZE), stress_cache->object_size, STRESS_OBJECT_ALIGNMENT, NULL, NULL);
		if (stress_cache->cache == NULL)
		{
			fprintf(stderr, "stress_slab_cache: failed to create cache %s\n", stress_cache_names[cache_index]);
			return 0;
		}
		stress_cache->live_count = 0;
		stress_cache->next_sequence_number = 0;
	}
	return 1;
}

static void stress_destroy_caches(stress_cache_t* caches, size_t cache_count)
{
	for (size_t cache_index = 0; cache_index < cache_count; cache_index++)
	{
		stress_cache_t* stress_cache = &caches[cache_index];
		for (size_t slot = 0; slot < stress_cache->live_count; slot++)
			slab_cache_free(stress_cache->cache, stress_cache->live_objects[slot]);
		stress_cache->live_count = 0;
		slab_cache_destroy(stress_cache->cache);
	}
}

int main(int argc, char** argv)
{
	size_t operation_count = STRESS_DEFAULT_OPERATION_COUNT;
	if (argc > 1)
	{
		char* end_pointer = NULL;
		unsigned long long parsed_count = strtoull(argv[1], &end_pointer, 10);
		if (end_pointer == argv[1] || *end_pointer != '\0' || parsed_count == 0)
		{
			fprintf(stderr, "usage: %s [operation_count]\n", argv[0]);
			return 1;
		}
		operation_count = (size_t)parsed_count;
	}

	stress_cache_t caches[STRESS_CACHE_COUNT];
	if (!stress_create_caches(caches, STRESS_CACHE_COUNT))
		return 1;

	for (size_t operation = 0; operation < operation_count; operation++)
	{
		size_t cache_index = (size_t)(stress_next_random() % STRESS_CACHE_COUNT);
		stress_cache_t* stress_cache = &caches[cache_index];

		if ((stress_next_random() & 1) != 0)
		{
			if (!stress_allocate_object(stress_cache, cache_index))
				return 1;
		}
		else if (!stress_free_object(stress_cache, cache_index))
			return 1;

		if ((operation + 1) % STRESS_OVERLAP_CHECK_INTERVAL == 0)
		{
			if (!stress_check_no_overlaps(caches, STRESS_CACHE_COUNT))
				return 1;
		}
	}

	stress_destroy_caches(caches, STRESS_CACHE_COUNT);

	printf("stress_slab_cache: OK %zu operations\n", operation_count);
	return 0;
}