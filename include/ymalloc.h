#ifndef YMALLOC_H
#define YMALLOC_H

#include <stddef.h>

/* Public API. Sizes above 8192 bytes return NULL until session 2 adds the
 * large-allocation path. */

/* Allocates size bytes. Returns NULL when size is above 8192 (session 2
 * will serve large sizes); NULL is never returned for other failures in
 * session 1 unless the OS refuses memory. */
void* ym_malloc(size_t size);

/* Frees a pointer returned by ym_malloc. NULL is ignored. */
void ym_free(void* pointer);

/* Flushes the calling thread's remote free cache. */
void ym_thread_flush(void);

#endif