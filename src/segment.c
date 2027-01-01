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
 * clear, slab 0 is the header), free_slab_count = 63, dirty_mask = 0 (fresh
 * OS memory counts as decommitted, 14.2). Memory from the OS is zeroed, so
 * slab metadata starts zeroed. Returns NULL on failure. */
ym_segment_t* ym_segment_create(struct ym_heap_s* heap)
{
	ym_segment_t* segment = ym_os_reserve_aligned(YM_SEGMENT_SIZE, YM_SEGMENT_SIZE);
	if (segment == NULL)
		return NULL;

	segment->heap = heap;
	segment->next = NULL;
	segment->free_slab_count = YM_SLABS_PER_SEGMENT - 1;
	segment->free_slab_mask = ~((uint64_t)1);
	segment->dirty_mask = 0;
	segment->retire_time = 0;

	return segment;
}

void ym_segment_destroy(ym_segment_t* segment)
{
	if (segment == NULL)
		return;

	ym_os_release(segment, YM_SEGMENT_SIZE);
}

/* Bit i is set in the result when bits i to i + count - 1 of mask are all
 * set, so the lowest set bit is the lowest start of a free run of count. */
static uint64_t free_run_starts(uint64_t mask, unsigned count)
{
	uint64_t run = mask;
	for (unsigned k = 1; k < count; k++)
		run &= mask >> k;
	return run;
}

/* Takes the lowest run of count consecutive free slabs (count 1 to 63),
 * clears their bits, decrements free_slab_count, zeroes the metadata of every
 * slab in the run, writes span_slabs into the head and head_offset into the
 * followers, and returns the head. Returns NULL when no such run exists. */
ym_slab_t* ym_segment_take_span(ym_segment_t* segment, unsigned count)
{
	assert(count >= 1 && count <= YM_SLABS_PER_SEGMENT - 1);

	uint64_t run = free_run_starts(segment->free_slab_mask, count);
	if (run == 0)
		return NULL;

	unsigned head_index = (unsigned)__builtin_ctzll((unsigned long long)run);
	uint64_t run_bits = (((uint64_t)1 << count) - 1) << head_index;

	segment->free_slab_mask &= ~run_bits;
	segment->free_slab_count -= count;

	/* A slab whose dirty bit is clear may have been decommitted by
	 * ym_segment_purge; recommit the span before reusing it. The call is a
	 * no-op on macOS, where decommit remaps fresh zeroed memory (14.1). */
	if ((segment->dirty_mask & run_bits) != run_bits)
		ym_os_recommit(ym_segment_slab_start(segment, head_index), (size_t)count * YM_SLAB_SIZE);
	segment->dirty_mask &= ~run_bits;

	ym_slab_t* head = &segment->slabs[head_index];
	for (unsigned offset = 0; offset < count; offset++)
	{
		ym_slab_t* slab = &segment->slabs[head_index + offset];
		memset(slab, 0, sizeof(*slab));
		slab->head_offset = (uint8_t)offset;
	}
	head->span_slabs = (uint8_t)count;

	return head;
}

/* Gives a span back: asserts the head is a head (head_offset 0, index not 0,
 * span_slabs at least 1) and that the run's bits are clear, sets the bits
 * again and marks them dirty, marks the retirement pending (retire_time = 0),
 * increments free_slab_count by span_slabs, clears the followers' head_offset. */
void ym_segment_return_span(ym_slab_t* head)
{
	ym_segment_t* segment = ym_segment_of_slab(head);
	size_t head_index = ym_slab_index_of_metadata(head);
	unsigned span_slabs = head->span_slabs;
	uint64_t span_bits;

	assert(head->head_offset == 0); /* only span heads can be returned */
	assert(head_index != 0);        /* slab 0 is the header, never returned */
	assert(span_slabs >= 1);        /* single slabs are spans of one */

	for (unsigned offset = 0; offset < span_slabs; offset++)
		assert((segment->free_slab_mask & ((uint64_t)1 << (head_index + offset))) == 0);

	span_bits = (((uint64_t)1 << span_slabs) - 1) << head_index;
	segment->free_slab_mask |= span_bits;
	segment->dirty_mask |= span_bits;
	segment->retire_time = 0; /* 0 = retired since the last purge check */
	segment->free_slab_count += span_slabs;

	for (unsigned offset = 1; offset < span_slabs; offset++)
		segment->slabs[head_index + offset].head_offset = 0;
}

/* Decommits every maximal run of dirty slabs, one ym_os_decommit per run,
 * clears those dirty bits, and returns the number of slabs purged. Slab 0 is
 * the header and never dirty, so a run is at most 63 slabs long and the
 * shifts below cannot overflow. Owner thread only. */
size_t ym_segment_purge(ym_segment_t* segment)
{
	size_t purged = 0;
	uint64_t mask = segment->dirty_mask;

	while (mask != 0)
	{
		unsigned first = (unsigned)__builtin_ctzll((unsigned long long)mask);
		unsigned run_length = (unsigned)__builtin_ctzll((unsigned long long)~(mask >> first));
		uint64_t run_bits = (((uint64_t)1 << run_length) - 1) << first;

		ym_os_decommit(ym_segment_slab_start(segment, first), (size_t)run_length * YM_SLAB_SIZE);
		segment->dirty_mask &= ~run_bits;
		mask &= ~run_bits;
		purged += run_length;
	}

	return purged;
}

/* 1 when a run of count consecutive free slabs exists, 0 otherwise. No side
 * effects. */
int ym_segment_can_take_span(const ym_segment_t* segment, unsigned count)
{
	if (count == 0 || count > YM_SLABS_PER_SEGMENT - 1)
		return 0;

	return free_run_starts(segment->free_slab_mask, count) != 0;
}

/* Takes the lowest-index free slab: ym_segment_take_span(segment, 1). */
ym_slab_t* ym_segment_take_slab(ym_segment_t* segment)
{
	return ym_segment_take_span(segment, 1);
}

/* Gives a slab back: ym_segment_return_span(slab). */
void ym_segment_return_slab(ym_slab_t* slab)
{
	ym_segment_return_span(slab);
}