/*
 * ym_rename.h - compile-time renaming of the allocation functions for the
 * ymalloc builds of the external benchmarks.
 *
 * Compile-time renaming until the session 4 drop-in library exists; covers
 * only calls in the benchmark's own source, not allocations done inside libc
 * or in the benchmarks' own helpers.
 */

#ifndef YM_RENAME_H
#define YM_RENAME_H

#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif

#include "ymalloc.h"

#define malloc ym_malloc
#define free ym_free
#define calloc ym_calloc
#define realloc ym_realloc
#define posix_memalign ym_posix_memalign
#define aligned_alloc ym_aligned_alloc
#define memalign ym_memalign
#define valloc ym_valloc
#define malloc_usable_size ym_usable_size

#endif