#ifndef YM_LARGE_H
#define YM_LARGE_H

#include <stddef.h>
#include <stdint.h>

#include "segment.h"

/* Limits of the process-wide cache of freed large regions (DESIGN 12.2). */
#define YM_LARGE_CACHE_ENTRIES 16
/* Cached regions stay resident until the decay releases them; pages past the
 * first are decommitted once a region has been cached for YM_PURGE_DELAY
 * (docs/DESIGN.md 14.3). */
#define YM_LARGE_CACHE_BYTES_MAXIMUM (1024 * 1024 * 1024)
/* Twice the purge delay: a cached region is decommitted after
 * YM_PURGE_DELAY and unmapped after this long. */
#define YM_LARGE_CACHE_DECAY_DEFAULT (2 * (uint64_t)YM_PURGE_DELAY)

/* Large objects (docs/DESIGN.md 12.2): sizes above YM_MEDIUM_SIZE_MAXIMUM
 * get their own OS region. The first page holds the ym_segment_t header,
 * the user pointer is region + page_size, and ym_segment_of(pointer) finds
 * the region again. No heap is involved; frees go through ym_free's remote
 * path, which dispatches on the YM_KIND_LARGE strategy byte. */

/* Reserves a region of round_up(size + page_size, page_size) bytes aligned
 * to YM_SEGMENT_SIZE and returns region + page_size. A freshly reserved
 * region is zeroed; a region reused from the large cache is NOT zeroed and
 * keeps the previous contents. Returns NULL on overflow or when the OS
 * refuses memory. */
void* ym_large_allocate(size_t size);

/* Same as ym_large_allocate, but the returned memory is zeroed: freshly
 * reserved regions already are, cached ones get a memset. Used by
 * ym_calloc (docs/DESIGN.md 12.4). */
void* ym_large_allocate_zeroed(size_t size);

/* Like ym_large_allocate, but the user pointer is aligned to alignment: the
 * region is reserved from the OS (never from the large cache) aligned to
 * YM_SEGMENT_SIZE and the user pointer sits at region + max(page_size,
 * alignment). The header records the offset in large_user_offset so
 * ym_large_usable_size and ym_free keep working. Returns NULL on overflow or
 * when the OS refuses memory. */
void* ym_large_allocate_aligned(size_t size, size_t alignment);

/* Like ym_large_allocate, but the region is reserved straight from the OS
 * (never from the large cache) at max(2 * round_up(size + page_size,
 * page_size), YM_SEGMENT_SIZE) bytes, so a realloc that grows the block has
 * virtual headroom to grow into; unused virtual space costs no memory because
 * the reservation is lazy. The user offset is page_size and
 * large_requested_size is size. Returns NULL on overflow or when the OS
 * refuses memory. */
void* ym_large_allocate_with_headroom(size_t size);

/* Grows or shrinks a large region pointed to by pointer: when
 * round_up(size + large_user_offset, page_size) still fits the reserved
 * region, large_requested_size is updated and pointer is returned (in
 * place). Otherwise a new headroom region is reserved, min(usable, size)
 * bytes are copied into it, the old region is freed into the large cache and
 * the new pointer is returned. Returns NULL on overflow or when the OS
 * refuses memory, leaving the old block intact and errno set to ENOMEM. */
void* ym_large_reallocate(void* pointer, size_t size);

/* Puts a large region returned by ym_large_allocate into the process-wide
 * cache, or releases it to the OS when the cache is full, expired, or the
 * region is too big to keep. */
void ym_large_free(ym_segment_t* region);

/* Bytes the caller may use in a large region: large_region_size - page_size. */
size_t ym_large_usable_size(const ym_segment_t* region);

/* Forces the large cache purge (docs/DESIGN.md 14.3): takes large_cache_lock
 * and decommits everything past the first page of every entry, regardless of
 * age. Called by ym_collect. */
void ym_large_cache_purge(void);

/* Test hooks for the large cache. For unit and stress tests only; not part
 * of the allocator's internal API. */
unsigned ym_large_cache_count(void);
size_t ym_large_cache_bytes(void);
void ym_large_cache_flush(void);
void ym_large_cache_set_decay_nanoseconds(uint64_t decay);
/* Returns the decommitted flag of cache entry index, or -1 when index is
 * out of range. */
int ym_large_cache_debug_decommitted(unsigned index);

#endif