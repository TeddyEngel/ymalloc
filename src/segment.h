#ifndef YM_SEGMENT_H
#define YM_SEGMENT_H

#include <stddef.h>
#include <stdint.h>

#include "platform/atomic.h"
#include "ym_common.h"

struct ym_heap_s;   /* forward */

typedef struct ym_block_s
{
	struct ym_block_s* next;
} ym_block_t;

typedef struct ym_slab_s
{
	/* hot: owner thread only */
	ym_block_t* free;                 /* allocation pops from here */
	ym_block_t* local_free;           /* owner frees push here, moved to free on the slow path */
	uint32_t used;                    /* objects handed out and not yet collected back, includes remote frees in flight */
	uint32_t capacity;                /* objects carved so far (bump pointer) */
	uint32_t reserved;                /* objects that fit in the slab */
	uint32_t object_size;             /* class size, including any link padding */
	uint32_t link_offset;             /* offset of the free-list link inside a free object, 0 for malloc classes */
	uint16_t class_index;
	uint8_t strategy;                 /* YM_STRATEGY_A or YM_KIND_LARGE, see sections 8 and 12.3 */
	uint8_t in_full;                  /* 1 when on the heap's full list, owner thread only */
	uint8_t head_offset;              /* distance in slabs from the span head, 0 for heads and single slabs */
	uint8_t span_slabs;               /* heads: number of slabs in the span (1 for single slabs) */
	_Atomic(struct ym_heap_s*) owner; /* written once when the slab is initialised; read by any thread, see 5.1 */
	char* start;                      /* first object */
	struct ym_slab_s* next;           /* heap class list, owner thread only */
	struct ym_slab_s* previous;
	/* shared */
	_Atomic(uintptr_t) remote_free;   /* MPSC stack of blocks, low 2 bits are the notify state (section 6) */
	struct ym_slab_s* notify_next;    /* link in heap->notified_slabs, written by the single notifier, see 6.3 */
} ym_slab_t;

typedef struct ym_segment_s
{
	struct ym_heap_s* heap;               /* owning heap, never changes in session 1 */
	struct ym_segment_s* next;            /* heap's segment list, owner thread only */
	uint32_t free_slab_count;             /* owner thread only */
	uint64_t free_slab_mask;              /* bit i set = slab i unused; bit 0 always clear; owner thread only */
	/* Large regions only (12.2). They sit before slabs[] so that every field
	 * a large region uses stays inside its first page on 4 KiB-page systems,
	 * where the whole struct is larger than a page. */
	size_t large_region_size;             /* bytes reserved */
	size_t large_requested_size;          /* bytes the caller asked for */
	size_t large_user_offset;             /* bytes from region start to the user pointer */
	uint64_t dirty_mask;                  /* bit i set = slab i is free but its pages are still resident; owner thread only */
	uint64_t retire_time;                 /* when ym_heap_purge last stamped this retire; 0 = retired since the last purge check; owner thread only */
	ym_slab_t slabs[YM_SLABS_PER_SEGMENT];/* slabs[0] is unused padding so the index math stays simple */
} ym_segment_t;

/* Slab 0 holds the segment header, so the header and all slab metadata must
 * fit inside one slab. Metadata structs stay below one cache line (6.2). */
_Static_assert(sizeof(ym_segment_t) <= YM_SLAB_SIZE, "segment header must fit in slab 0");
_Static_assert(sizeof(ym_slab_t) <= 128, "slab metadata must stay below 128 bytes");

/* Low 2 bits of slab->remote_free carry the notify state (section 6.3).
 * All block pointers are at least 8-byte aligned, so the bits are free. */
#define YM_NOTIFY_NONE  ((uintptr_t)0)
#define YM_NOTIFY_WATCH ((uintptr_t)1)
/* A notifier is in flight or the slab is linked in the owner's notified_slabs;
 * only the owner's drain clears it. */
#define YM_NOTIFY_NOTIFIED ((uintptr_t)2)
#define YM_NOTIFY_MASK  ((uintptr_t)3)

/* Per-class slow-path strategy (section 8). */
#define YM_STRATEGY_A 0
/* Strategy byte of a large region's slabs[0] (section 12.3). */
#define YM_KIND_LARGE 3

/* No locks below: a segment belongs to one heap, and only the owning heap's
 * thread creates, destroys, and takes or returns slabs of its segments. */

/* Reserves a 4 MiB aligned segment from the OS and initialises the header:
 * heap set, next NULL, free_slab_mask has bits 1 to 63 set (bit 0 clear,
 * slab 0 is the header), free_slab_count = 63, dirty_mask = 0 (fresh OS
 * memory counts as decommitted, 14.2). Memory from the OS is
 * zeroed, so slab metadata starts zeroed. Returns NULL on failure. */
ym_segment_t* ym_segment_create(struct ym_heap_s* heap);

/* Releases the segment memory back to the OS. */
void ym_segment_destroy(ym_segment_t* segment);

/* Takes the lowest run of count consecutive free slabs (count 1 to 63),
 * clears their bits and dirty bits, recommits the span when any of its slabs
 * was decommitted, decrements free_slab_count, zeroes the metadata of every
 * slab in the run, writes span_slabs into the head and head_offset into the
 * followers, and returns the head. NULL when no such run exists. */
ym_slab_t* ym_segment_take_span(ym_segment_t* segment, unsigned count);

/* Gives a span back: asserts the head is a head (head_offset 0, index not 0,
 * span_slabs at least 1) and that the run's bits are clear, sets the bits
 * again and marks them dirty, marks the retirement pending (retire_time = 0),
 * increments
 * free_slab_count by span_slabs, clears the followers' head_offset. */
void ym_segment_return_span(ym_slab_t* head);

/* Decommits every maximal run of dirty slabs (one ym_os_decommit per run),
 * clears those dirty bits, and returns the number of slabs purged. Owner
 * thread only. */
size_t ym_segment_purge(ym_segment_t* segment);

/* 1 when a run of count consecutive free slabs exists, 0 otherwise. No side
 * effects. */
int ym_segment_can_take_span(const ym_segment_t* segment, unsigned count);

/* Takes the lowest-index free slab: ym_segment_take_span(segment, 1). */
ym_slab_t* ym_segment_take_slab(ym_segment_t* segment);

/* Gives a slab back: ym_segment_return_span(slab). */
void ym_segment_return_slab(ym_slab_t* slab);

/* Segment containing pointer: mask off the low YM_SEGMENT_SHIFT bits. */
YM_INLINE ym_segment_t* ym_segment_of(const void* pointer)
{
	return (ym_segment_t*)((uintptr_t)pointer & ~(uintptr_t)(YM_SEGMENT_SIZE - 1));
}

/* Index of the slab containing pointer, 0 to YM_SLABS_PER_SEGMENT - 1. */
YM_INLINE size_t ym_slab_index_of(const ym_segment_t* segment, const void* pointer)
{
	return (size_t)(((uintptr_t)pointer - (uintptr_t)segment) >> YM_SLAB_SHIFT);
}

/* Slab metadata for the slab containing pointer, stepped back to the head of
 * the span the slab belongs to via head_offset (12.1). */
YM_INLINE ym_slab_t* ym_slab_of(ym_segment_t* segment, const void* pointer)
{
	ym_slab_t* slab = &segment->slabs[ym_slab_index_of(segment, pointer)];
	return slab - slab->head_offset;
}

/* First byte of the slab with the given index. */
YM_INLINE char* ym_segment_slab_start(ym_segment_t* segment, size_t slab_index)
{
	return (char*)segment + (slab_index << YM_SLAB_SHIFT);
}

/* Segment whose header contains this slab metadata: the metadata lives in
 * slab 0, so masking the metadata address gives the segment base. */
YM_INLINE ym_segment_t* ym_segment_of_slab(const ym_slab_t* slab)
{
	return (ym_segment_t*)((uintptr_t)slab & ~(uintptr_t)(YM_SEGMENT_SIZE - 1));
}

/* Index of this slab metadata struct inside its segment's slabs array. */
YM_INLINE size_t ym_slab_index_of_metadata(const ym_slab_t* slab)
{
	return (size_t)(slab - ym_segment_of_slab(slab)->slabs);
}

#endif