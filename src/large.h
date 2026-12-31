#ifndef YM_LARGE_H
#define YM_LARGE_H

#include <stddef.h>

#include "segment.h"

/* Large objects (docs/DESIGN.md 12.2): sizes above YM_MEDIUM_SIZE_MAXIMUM
 * get their own OS region. The first page holds the ym_segment_t header,
 * the user pointer is region + page_size, and ym_segment_of(pointer) finds
 * the region again. No heap is involved; frees go through ym_free's remote
 * path, which dispatches on the YM_KIND_LARGE strategy byte. */

/* Reserves a region of round_up(size + page_size, page_size) bytes aligned
 * to YM_SEGMENT_SIZE and returns region + page_size. The region memory is
 * zeroed. Returns NULL on overflow or when the OS refuses memory. */
void* ym_large_allocate(size_t size);

/* Releases a large region returned by ym_large_allocate. */
void ym_large_free(ym_segment_t* region);

/* Bytes the caller may use in a large region: large_region_size - page_size. */
size_t ym_large_usable_size(const ym_segment_t* region);

#endif