#include "large.h"

#include <stdint.h>

#include "platform/atomic.h"
#include "platform/os.h"
#include "ym_common.h"

/* Large objects (docs/DESIGN.md 12.2). Each large allocation reserves its own
 * segment-aligned region; the header sits in the first page and the user
 * pointer is region + page_size, so ym_segment_of finds the region again. */

void* ym_large_allocate(size_t size)
{
	size_t page_size = ym_os_page_size();

	/* Reject size + page_size overflow and the round-up overflow before
	 * touching the OS. */
	if (size > SIZE_MAX - page_size)
		return NULL;
	size_t with_page = size + page_size;
	if (with_page > SIZE_MAX - (page_size - 1))
		return NULL;
	size_t region_size = ((with_page + page_size - 1) / page_size) * page_size;

	void* region = ym_os_reserve_aligned(region_size, YM_SEGMENT_SIZE);
	if (region == NULL)
		return NULL;

	ym_segment_t* header = region;
	header->heap = NULL;
	header->next = NULL;
	header->free_slab_mask = 0;
	header->free_slab_count = 0;
	header->large_region_size = region_size;
	header->large_requested_size = size;
	header->slabs[0].strategy = YM_KIND_LARGE;
	header->slabs[0].span_slabs = 1;
	/* release: pairs with the relaxed owner load in ym_free(), so a thread
	 * that sees the pointer sees a fully published header (DESIGN 12.2). */
	ym_atomic_store_release(&header->slabs[0].owner, NULL);

	return (char*)region + page_size;
}

void ym_large_free(ym_segment_t* region)
{
	ym_os_release(region, region->large_region_size);
}

size_t ym_large_usable_size(const ym_segment_t* region)
{
	return region->large_region_size - ym_os_page_size();
}