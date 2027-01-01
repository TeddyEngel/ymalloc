#ifndef YM_PLATFORM_OS_H
#define YM_PLATFORM_OS_H

#include <stddef.h>
#include <stdint.h>

/* Returns the OS page size, cached after the first call. */
size_t ym_os_page_size(void);

/* Reserves size bytes of zero-filled memory aligned to alignment.
 * size and alignment must be multiples of the page size and alignment must
 * be a power of two, otherwise the call returns NULL. Returns NULL on
 * failure. */
void* ym_os_reserve_aligned(size_t size, size_t alignment);

/* Releases memory previously returned by ym_os_reserve_aligned. */
void ym_os_release(void* address, size_t size);

/* Lets the OS reclaim the physical pages of [address, address + size). The
 * contents of decommitted pages are lost. Both arguments must be page
 * aligned. The call is advisory and may silently fail. */
void ym_os_decommit(void* address, size_t size);

/* Makes pages previously decommitted with ym_os_decommit usable again before
 * reusing them. Both arguments must be page aligned. */
void ym_os_recommit(void* address, size_t size);

/* Monotonic clock in nanoseconds, for measuring cache ages. Returns 0 if
 * the clock is unavailable. Any thread may call it. */
uint64_t ym_os_now_nanoseconds(void);

/* Cheap monotonic clock in nanoseconds with millisecond-level precision,
 * for purge and decay ages: CLOCK_UPTIME_RAW_APPROX on macOS (3 ns against
 * 16 ns for CLOCK_MONOTONIC), CLOCK_MONOTONIC_COARSE on Linux. Any thread. */
uint64_t ym_os_now_coarse_nanoseconds(void);

#endif