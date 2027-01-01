#include "large.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "platform/atomic.h"
#include "platform/lock.h"
#include "platform/os.h"
#include "ym_common.h"
#include "ymalloc.h"

/* Large objects (docs/DESIGN.md 12.2). Each large allocation reserves its own
 * segment-aligned region; the header sits in the first page and the user
 * pointer is region + page_size, so ym_segment_of finds the region again.
 * Freed regions go into a process-wide cache (12.2): up to YM_LARGE_CACHE_ENTRIES
 * regions, at most YM_LARGE_CACHE_BYTES_MAXIMUM bytes in total, released after
 * YM_LARGE_CACHE_DECAY_DEFAULT nanoseconds of being unused. */

/* One cached region. All fields are guarded by large_cache_lock and may be
 * read or written by any thread while holding it. */
typedef struct large_cache_entry_s
{
	ym_segment_t* region;   /* region base, guarded by large_cache_lock */
	size_t region_size;     /* reserved bytes, guarded by large_cache_lock */
	uint64_t freed_at;      /* ym_os_now_coarse_nanoseconds() at free, guarded by large_cache_lock */
	int decommitted;        /* pages past the first were decommitted, guarded by large_cache_lock */
} large_cache_entry_t;

/* Regions waiting to be released to the OS after large_cache_lock is dropped.
 * Worst case: every cached entry expires or is evicted, plus the region being
 * freed itself. Guarded by nothing; local to the calling thread. */
typedef struct large_release_list_s
{
	ym_segment_t* regions[YM_LARGE_CACHE_ENTRIES + 2];
	size_t sizes[YM_LARGE_CACHE_ENTRIES + 2];
	size_t count;
} large_release_list_t;

/* Guards every field below; any thread may acquire it on any path. */
static ym_lock_t large_cache_lock = YM_LOCK_INITIALIZER;
/* Cached regions ordered by free time, oldest first; only the first
 * large_cache_entry_count slots are used. Guarded by large_cache_lock. */
static large_cache_entry_t large_cache_entries[YM_LARGE_CACHE_ENTRIES];
/* Number of live cache entries, 0 to YM_LARGE_CACHE_ENTRIES. Guarded by
 * large_cache_lock. */
static unsigned large_cache_entry_count;
/* Sum of the cached region sizes, never above YM_LARGE_CACHE_BYTES_MAXIMUM
 * after a free completes. Guarded by large_cache_lock. */
static size_t large_cache_bytes;
/* Entries older than this are released at the next free. Guarded by
 * large_cache_lock. */
static uint64_t large_cache_decay_nanoseconds = YM_LARGE_CACHE_DECAY_DEFAULT;

/* Finds a cached region that fits size: at least region_size bytes and not
 * more than a quarter larger than needed. Returns the entry index or -1.
 * Caller holds large_cache_lock. The subtraction form of the 25 % test avoids
 * overflow on huge region sizes. */
static int large_cache_find_fit(size_t region_size)
{
	for (unsigned i = 0; i < large_cache_entry_count; i++)
	{
		if (large_cache_entries[i].region_size >= region_size &&
				large_cache_entries[i].region_size - region_size <= region_size / 4)
			return (int)i;
	}
	return -1;
}

/* Removes the oldest cached entry and updates the byte total. Caller holds
 * large_cache_lock. */
static void large_cache_remove_oldest(void)
{
	large_cache_bytes -= large_cache_entries[0].region_size;
	for (unsigned i = 0; i + 1 < large_cache_entry_count; i++)
		large_cache_entries[i] = large_cache_entries[i + 1];
	large_cache_entry_count--;
}

/* Decommits everything past the first page of every cached entry that has
 * not been decommitted yet and has been cached for at least YM_PURGE_DELAY
 * (docs/DESIGN.md 14.3); with force nonzero, age is ignored. One ym_os_decommit
 * per region under the lock is acceptable. Caller holds large_cache_lock. */
static void large_cache_purge_locked(uint64_t now, int force)
{
	size_t page_size = ym_os_page_size();

	for (unsigned i = 0; i < large_cache_entry_count; i++)
	{
		large_cache_entry_t* entry = &large_cache_entries[i];
		if (entry->decommitted != 0)
			continue;
		if (!force && now - entry->freed_at < YM_PURGE_DELAY)
			continue;
		ym_os_decommit((char*)entry->region + page_size,
				entry->region_size - page_size);
		entry->decommitted = 1;
	}
}

/* Records a region for release after the lock is dropped. */
static void large_release_list_add(large_release_list_t* list, ym_segment_t* region, size_t region_size)
{
	list->regions[list->count] = region;
	list->sizes[list->count] = region_size;
	list->count++;
}

/* Shared body of ym_large_allocate and ym_large_allocate_zeroed. When the
 * region comes from the large cache, *from_cache is set to a nonzero value;
 * freshly reserved regions are zeroed by the OS and leave it zero. */
/* Serves a large allocation of size bytes from a region of at least
 * region_size bytes: a cached region within 25 % first, else fresh OS
 * memory. Sets *from_cache when the region was reused (its memory is not
 * zeroed). */
static void* large_allocate_region(size_t size, size_t region_size, int* from_cache)
{
	size_t page_size = ym_os_page_size();

	ym_lock_acquire(&large_cache_lock);
	large_cache_purge_locked(ym_os_now_coarse_nanoseconds(), 0);
	int cache_index = large_cache_find_fit(region_size);
	if (cache_index >= 0)
	{
		ym_segment_t* region = large_cache_entries[cache_index].region;
		if (large_cache_entries[cache_index].decommitted != 0)
			ym_os_recommit((char*)region + page_size,
					large_cache_entries[cache_index].region_size - page_size);
		large_cache_bytes -= large_cache_entries[cache_index].region_size;
		for (int i = cache_index; i + 1 < (int)large_cache_entry_count; i++)
			large_cache_entries[i] = large_cache_entries[i + 1];
		large_cache_entry_count--;
		/* The reused region is not zeroed; only the requested size changes.
		 * A cached region may come from an aligned allocation, so the user
		 * offset goes back to the plain large layout: region + page_size. */
		region->large_requested_size = size;
		region->large_user_offset = page_size;
		ym_lock_release(&large_cache_lock);
		if (from_cache != NULL)
			*from_cache = 1;
		return (char*)region + page_size;
	}
	ym_lock_release(&large_cache_lock);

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
	header->large_user_offset = page_size;
	header->slabs[0].strategy = YM_KIND_LARGE;
	header->slabs[0].span_slabs = 1;
	/* release: pairs with the relaxed owner load in ym_free(), so a thread
	 * that sees the pointer sees a fully published header (DESIGN 12.2). */
	ym_atomic_store_release(&header->slabs[0].owner, NULL);

	if (from_cache != NULL)
		*from_cache = 0;
	return (char*)region + page_size;
}

/* Plain large allocation: the region holds the header page plus size bytes
 * rounded up to the page size. NULL on overflow. */
static void* large_allocate(size_t size, int* from_cache)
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

	return large_allocate_region(size, region_size, from_cache);
}

void* ym_large_allocate_aligned(size_t size, size_t alignment)
{
	size_t page_size = ym_os_page_size();
	size_t offset = (alignment > page_size) ? alignment : page_size;

	/* Reject size + offset overflow and the round-up overflow before
	 * touching the OS. */
	if (size > SIZE_MAX - offset)
		return NULL;
	size_t with_offset = size + offset;
	if (with_offset > SIZE_MAX - (page_size - 1))
		return NULL;
	size_t region_size = ((with_offset + page_size - 1) / page_size) * page_size;

	/* Aligned requests never come from the large cache: the cache only
	 * guarantees YM_SEGMENT_SIZE alignment, which is exactly what the fresh
	 * reservation gives, and keeping aligned regions out of the cache keeps
	 * their header layout from leaking into plain reuse. */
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
	header->large_user_offset = offset;
	header->slabs[0].strategy = YM_KIND_LARGE;
	header->slabs[0].span_slabs = 1;
	/* The slab holding the user pointer must carry the large strategy byte:
	 * ym_free and ym_usable_size dispatch on the strategy of the slab that
	 * contains the pointer, which is not slab 0 when offset is above the
	 * slab size. */
	ym_slab_t* user_slab = &header->slabs[offset >> YM_SLAB_SHIFT];
	user_slab->strategy = YM_KIND_LARGE;
	user_slab->span_slabs = 1;
	/* release: pairs with the relaxed owner load in ym_free(), so a thread
	 * that sees the pointer sees a fully published header (DESIGN 12.2). */
	ym_atomic_store_release(&header->slabs[0].owner, NULL);
	ym_atomic_store_release(&user_slab->owner, NULL);

	return (char*)region + offset;
}

void* ym_large_allocate(size_t size)
{
	return large_allocate(size, NULL);
}

void* ym_large_allocate_zeroed(size_t size)
{
	int from_cache = 0;
	void* pointer = large_allocate(size, &from_cache);
	if (pointer != NULL && from_cache != 0)
		memset(pointer, 0, size);
	return pointer;
}

void* ym_large_allocate_with_headroom(size_t size)
{
	size_t page_size = ym_os_page_size();

	/* Reject size + page_size overflow, the round-up overflow and the
	 * doubling overflow before touching the OS. */
	if (size > SIZE_MAX - page_size)
		return NULL;
	size_t with_page = size + page_size;
	if (with_page > SIZE_MAX - (page_size - 1))
		return NULL;
	size_t rounded = ((with_page + page_size - 1) / page_size) * page_size;
	if (rounded > SIZE_MAX / 2)
		return NULL;
	size_t region_size = rounded * 2;
	if (region_size < YM_SEGMENT_SIZE)
		region_size = YM_SEGMENT_SIZE;

	/* A cached region of a previous headroom allocation fits the same
	 * request, so reusing it avoids fresh page faults on every buffer. */
	return large_allocate_region(size, region_size, NULL);
}

void* ym_large_reallocate(void* pointer, size_t size)
{
	ym_segment_t* region = ym_segment_of(pointer);
	size_t page_size = ym_os_page_size();
	size_t user_offset = region->large_user_offset;

	/* needed = round_up(size + user_offset, page_size); reject both
	 * overflow steps before touching anything. */
	if (size > SIZE_MAX - user_offset)
	{
		errno = ENOMEM;
		return NULL;
	}
	size_t with_offset = size + user_offset;
	if (with_offset > SIZE_MAX - (page_size - 1))
	{
		errno = ENOMEM;
		return NULL;
	}
	size_t needed = ((with_offset + page_size - 1) / page_size) * page_size;

	if (needed <= region->large_region_size)
	{
		/* The request fits the reserved region: grow or shrink in place. */
		region->large_requested_size = size;
		return pointer;
	}

	void* new_pointer = ym_large_allocate_with_headroom(size);
	if (new_pointer == NULL)
	{
		errno = ENOMEM;
		return NULL;
	}
	size_t old_usable = region->large_region_size - user_offset;
	memcpy(new_pointer, pointer, (old_usable < size) ? old_usable : size);
	/* The old region has no heap and the YM_KIND_LARGE strategy byte, so
	 * ym_free lands in ym_large_free and the region goes to the cache. */
	ym_free(pointer);
	return new_pointer;
}

void ym_large_free(ym_segment_t* region)
{
	if (region == NULL)
		return;

	large_release_list_t released;
	released.count = 0;

	ym_lock_acquire(&large_cache_lock);
	/* Read under the lock: entries are appended in lock order, so freed_at
	 * never exceeds now and the age subtraction cannot wrap. */
	uint64_t now = ym_os_now_coarse_nanoseconds();

	/* Drop entries whose age reached the decay time. The array is ordered
	 * oldest first, so the sweep stops at the first fresh entry. The test is
	 * >= so that a zero decay expires everything even when the clock tick has
	 * not advanced between two frees. */
	size_t fresh_from = 0;
	while (fresh_from < large_cache_entry_count &&
			now - large_cache_entries[fresh_from].freed_at >= large_cache_decay_nanoseconds)
	{
		large_release_list_add(&released, large_cache_entries[fresh_from].region,
				large_cache_entries[fresh_from].region_size);
		large_cache_bytes -= large_cache_entries[fresh_from].region_size;
		fresh_from++;
	}
	for (size_t i = fresh_from; i < large_cache_entry_count; i++)
		large_cache_entries[i - fresh_from] = large_cache_entries[i];
	large_cache_entry_count -= (unsigned)fresh_from;

	large_cache_purge_locked(now, 0);

	if (region->large_region_size > YM_LARGE_CACHE_BYTES_MAXIMUM)
	{
		/* Too big to be worth caching; release it directly. */
		large_release_list_add(&released, region, region->large_region_size);
	}
	else
	{
		/* Make room, then append. Evicting before appending is equivalent to
		 * appending and then evicting the oldest while over the limits. */
		while (large_cache_entry_count == YM_LARGE_CACHE_ENTRIES)
		{
			large_release_list_add(&released, large_cache_entries[0].region,
					large_cache_entries[0].region_size);
			large_cache_remove_oldest();
		}
		large_cache_entries[large_cache_entry_count].region = region;
		large_cache_entries[large_cache_entry_count].region_size = region->large_region_size;
		large_cache_entries[large_cache_entry_count].freed_at = now;
		large_cache_entries[large_cache_entry_count].decommitted = 0;
		large_cache_entry_count++;
		large_cache_bytes += region->large_region_size;
		while (large_cache_bytes > YM_LARGE_CACHE_BYTES_MAXIMUM)
		{
			large_release_list_add(&released, large_cache_entries[0].region,
					large_cache_entries[0].region_size);
			large_cache_remove_oldest();
		}
	}

	ym_lock_release(&large_cache_lock);

	/* Release outside the lock: ym_os_release may block. */
	for (size_t i = 0; i < released.count; i++)
		ym_os_release(released.regions[i], released.sizes[i]);
}

size_t ym_large_usable_size(const ym_segment_t* region)
{
	return region->large_region_size - region->large_user_offset;
}

unsigned ym_large_cache_count(void)
{
	ym_lock_acquire(&large_cache_lock);
	unsigned count = large_cache_entry_count;
	ym_lock_release(&large_cache_lock);
	return count;
}

size_t ym_large_cache_bytes(void)
{
	ym_lock_acquire(&large_cache_lock);
	size_t bytes = large_cache_bytes;
	ym_lock_release(&large_cache_lock);
	return bytes;
}

void ym_large_cache_flush(void)
{
	large_release_list_t released;
	released.count = 0;

	ym_lock_acquire(&large_cache_lock);
	for (unsigned i = 0; i < large_cache_entry_count; i++)
		large_release_list_add(&released, large_cache_entries[i].region,
				large_cache_entries[i].region_size);
	large_cache_entry_count = 0;
	large_cache_bytes = 0;
	ym_lock_release(&large_cache_lock);

	for (size_t i = 0; i < released.count; i++)
		ym_os_release(released.regions[i], released.sizes[i]);
}

void ym_large_cache_set_decay_nanoseconds(uint64_t decay)
{
	ym_lock_acquire(&large_cache_lock);
	large_cache_decay_nanoseconds = decay;
	ym_lock_release(&large_cache_lock);
}

void ym_large_cache_purge(void)
{
	ym_lock_acquire(&large_cache_lock);
	large_cache_purge_locked(ym_os_now_coarse_nanoseconds(), 1);
	ym_lock_release(&large_cache_lock);
}

int ym_large_cache_debug_decommitted(unsigned index)
{
	ym_lock_acquire(&large_cache_lock);
	int decommitted = (index < large_cache_entry_count)
			? large_cache_entries[index].decommitted
			: -1;
	ym_lock_release(&large_cache_lock);
	return decommitted;
}