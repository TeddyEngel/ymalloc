#ifndef YM_CACHE_H
#define YM_CACHE_H

#include <stddef.h>

/* Private definition of the public opaque cache type (include/ymalloc.h).
 * Tests include this header to inspect a cache's class index. */

struct ym_cache_s
{
	unsigned class_index; /* descriptor index, in [YM_CACHE_CLASS_FIRST, YM_CLASS_LIMIT) */
	char name[32];        /* truncated copy of the name given to ym_cache_create */
	size_t object_size;   /* the object size requested at creation, without link padding */
};

#endif