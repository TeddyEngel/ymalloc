#include "segment.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "platform/os.h"

/* Segment management (docs/DESIGN.md sections 3.1 and 3.2).
 *
 * No locks: a segment belongs to one heap, and only the owning heap's
 * thread creates, destroys, and takes or returns slabs of its segments. */

/* Reserves a 4 MiB segment aligned to 4 MiB from the OS and initialises the
 * header: heap set, next NULL, free_slab_mask has bits 1 to 63 set (bit 0
 * clear, slab 0 is the header), free_slab_count = 63. Memory from the OS is
 * zeroed, so slab metadata starts zeroed. Returns NULL on failure. */
ym_segment_t* ym_segment_create(struct ym_heap_s* heap)
{
	ym_segment_t* segment = ym_os_reserve_aligned(YM_SEGMENT_SIZE, YM_SEGMENT_SIZE);
	if (segment == NULL)
		return NULL;

	segment->heap = heap;
	segment->next = NULL;
	segment->free_slab_count = YM_SLABS_PER_SEGMENT - 1;
	segment->free_slab_mask = ~((uint64_t)1);

	return segment;
}

void ym_segment_destroy(ym_segment_t* segment)
{
	if (segment == NULL)
		return;

	ym_os_release(segment, YM_SEGMENT_SIZE);
}

/* Takes the lowest-index free slab, clears its bit in the mask, decrements
 * free_slab_count, zeroes its metadata struct, and returns it. Returns NULL
 * when no slab is free. */
ym_slab_t* ym_segment_take_slab(ym_segment_t* segment)
{
	if (segment->free_slab_count == 0)
		return NULL;

	unsigned slab_index = (unsigned)__builtin_ctzll((unsigned long long)segment->free_slab_mask);

	segment->free_slab_mask &= ~((uint64_t)1 << slab_index);
	segment->free_slab_count--;

	ym_slab_t* slab = &segment->slabs[slab_index];
	memset(slab, 0, sizeof(*slab));
	return slab;
}

/* Gives a slab back: asserts its bit is clear and its index is not 0, then
 * sets the bit and increments free_slab_count. */
void ym_segment_return_slab(ym_slab_t* slab)
{
	ym_segment_t* segment = ym_segment_of_slab(slab);
	size_t slab_index = ym_slab_index_of_metadata(slab);
	uint64_t slab_bit = (uint64_t)1 << slab_index;

	assert(slab_index != 0);                           /* slab 0 is the header, never returned */
	assert((segment->free_slab_mask & slab_bit) == 0); /* the slab must not already be free */

	segment->free_slab_mask |= slab_bit;
	segment->free_slab_count++;
}