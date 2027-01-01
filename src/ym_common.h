#ifndef YM_COMMON_H
#define YM_COMMON_H

#include <stddef.h>

#define YM_LIKELY(x)   __builtin_expect(!!(x), 1)
#define YM_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define YM_INLINE      static inline __attribute__((always_inline))
#define YM_NOINLINE    __attribute__((noinline))
#define YM_HOT         __attribute__((hot))
#define YM_COLD        __attribute__((cold))
#define YM_ALIGNED(n)  __attribute__((aligned(n)))

#if defined(__APPLE__) && defined(__aarch64__)
#define YM_CACHE_LINE 128
#else
#define YM_CACHE_LINE 64
#endif

#define YM_SEGMENT_SHIFT 22
#define YM_SEGMENT_SIZE ((size_t)1 << YM_SEGMENT_SHIFT)
#define YM_SLAB_SHIFT 16
#define YM_SLAB_SIZE ((size_t)1 << YM_SLAB_SHIFT)
#define YM_SLABS_PER_SEGMENT (YM_SEGMENT_SIZE / YM_SLAB_SIZE)

/* Memory return (docs/DESIGN.md 14.2, 14.3): retired spans and large cache
 * regions are decommitted once they have been idle for this long. */
#define YM_PURGE_DELAY 1000000000ull

_Static_assert(YM_SLABS_PER_SEGMENT == 64, "YM_SEGMENT_SIZE must be 64 times YM_SLAB_SIZE");

#endif