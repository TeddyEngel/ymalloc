#ifndef YMALLOC_H
#define YMALLOC_H

#include <stddef.h>

/* Public API. All sizes are served; small and medium sizes come from heap
 * slabs, sizes above 262144 bytes from their own OS region. */

/* Allocates size bytes. All sizes are served; NULL is returned only when the
 * OS refuses memory or size + header would overflow. */
void* ym_malloc(size_t size);

/* Frees a pointer returned by ym_malloc. NULL is ignored. */
void ym_free(void* pointer);

/* Bytes the caller may use at pointer (docs/DESIGN.md 12.4): the size class
 * size for heap blocks, large_region_size - page_size for large regions, and
 * 0 for NULL. */
size_t ym_usable_size(const void* pointer);

/* Allocates count * size bytes, zeroed (docs/DESIGN.md 12.4). Returns NULL
 * and sets errno to ENOMEM when the product overflows size_t or the OS
 * refuses memory. */
void* ym_calloc(size_t count, size_t size);

/* Reallocates pointer to size bytes (docs/DESIGN.md 12.4). A NULL pointer
 * behaves like ym_malloc(size); size 0 frees the block and returns
 * ym_malloc(0). When size fits the current usable size and is at least half
 * of it, the same pointer is returned. Otherwise the contents up to
 * min(usable, size) are copied into a new block. Returns NULL and sets errno
 * to ENOMEM when the size is impossible or the OS refuses memory; the
 * original block is left untouched. */
void* ym_realloc(void* pointer, size_t size);

/* Aligned allocation (docs/DESIGN.md 12.4). alignment must be a power of
 * two; alignments at or above the segment size (4 MiB) are rejected because
 * the region header must stay inside the segment-aligned region. Allocation
 * failures set errno to ENOMEM and return NULL (or ENOMEM from
 * ym_posix_memalign); the fast paths are unaffected. */

/* Allocates size bytes aligned to alignment. Returns 0 and sets *result on
 * success. Returns EINVAL and leaves *result untouched when alignment is not
 * a power of two or not a multiple of sizeof(void*); returns ENOMEM when the
 * allocation fails. */
int ym_posix_memalign(void** result, size_t alignment, size_t size);

/* Allocates size bytes aligned to alignment, which must be a power of two;
 * otherwise returns NULL and sets errno to EINVAL. Returns NULL and sets errno
 * to ENOMEM when the allocation fails. */
void* ym_aligned_alloc(size_t alignment, size_t size);

/* Like ym_aligned_alloc, but alignments below sizeof(void*) are raised to
 * sizeof(void*). */
void* ym_memalign(size_t alignment, size_t size);

/* ym_memalign(ym_os_page_size(), size): allocates size bytes on a page
 * boundary. */
void* ym_valloc(size_t size);

/* Flushes the calling thread's remote free cache. */
void ym_thread_flush(void);

/* Forces memory return on the calling thread's heap (docs/DESIGN.md 14.2):
 * flushes its remote free cache, then purges the retired spans, decommitting
 * the dirty slabs and releasing the fully free segments beyond the segment
 * cache. A no-op when the calling thread has no heap. The large region cache
 * purge (14.3) is added in a later session. */
void ym_collect(void);

/* Fixed-size caches (docs/DESIGN.md section 9). A cache serves objects of
 * one fixed size from its own heap slabs; at most YM_CACHE_LIMIT (256)
 * caches exist at once.
 *
 * Session 1 limitation of ym_cache_destroy: it requires that every object
 * of the cache has been freed and that either only the calling thread ever
 * used the cache, or that every other thread using it has exited (their
 * heaps were pooled and their empty slabs retired at exit). Calling it in
 * any other situation is undefined behaviour. */

typedef struct ym_cache_s ym_cache_t;

/* Creates a cache for objects of object_size bytes, aligned to align
 * (0 or 8 means 8; otherwise a power of two up to 4096). constructor, when
 * not NULL, runs on every object when it is first carved from a slab; it
 * must not allocate. destructor, when not NULL, runs on every carved object
 * when a slab is retired or the cache is destroyed; a destructor without a
 * constructor is allowed. object_size must be at least 1 and the resulting
 * slab footprint at most 8192 bytes; NULL on invalid parameters or when the
 * cache class table is full. */
ym_cache_t* ym_cache_create(const char* name, size_t object_size, size_t align,
	void (*constructor)(void*, size_t), void (*destructor)(void*, size_t));

/* Destroys a cache. See the session 1 limitation above. */
void ym_cache_destroy(ym_cache_t* cache);

/* Allocates one object from the calling thread's view of the cache. NULL
 * only when the OS refuses memory. */
void* ym_cache_alloc(ym_cache_t* cache);

/* Frees an object that came from the cache. NULL object is ignored. */
void ym_cache_free(ym_cache_t* cache, void* object);

/* Retires every empty slab of the cache in the calling thread's heap,
 * running destructors. Slabs of other threads are reaped by those threads. */
void ym_cache_reap(ym_cache_t* cache);

/* The cache name passed to ym_cache_create (truncated to 31 characters). */
const char* ym_cache_name(const ym_cache_t* cache);

#endif