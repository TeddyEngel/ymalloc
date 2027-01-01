#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "platform/os.h"

#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* Any thread may write the same value here, so a benign race is acceptable;
 * the atomic keeps ThreadSanitizer quiet. */
static _Atomic size_t cached_page_size;

size_t ym_os_page_size(void)
{
	size_t page_size = atomic_load_explicit(&cached_page_size, memory_order_relaxed);
	if (page_size != 0)
		return page_size;

	long system_page_size = sysconf(_SC_PAGESIZE);
	page_size = (size_t)system_page_size;
	atomic_store_explicit(&cached_page_size, page_size, memory_order_relaxed);

	return page_size;
}

void* ym_os_reserve_aligned(size_t size, size_t alignment)
{
	size_t page_size = ym_os_page_size();

	if (size == 0 || size % page_size != 0)
		return NULL;
	if (alignment == 0 || (alignment & (alignment - 1)) != 0)
		return NULL;
	if (alignment % page_size != 0)
		return NULL;

	if (alignment <= page_size)
	{
		void* address = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (address == MAP_FAILED)
			return NULL;

		return address;
	}

	/* Over-reserve by one alignment unit, then unmap the leading and trailing
	 * excess so that exactly [aligned, aligned + size) stays mapped. */
	void* base = mmap(NULL, size + alignment, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED)
		return NULL;

	uintptr_t base_address = (uintptr_t)base;
	uintptr_t aligned_address = (base_address + alignment - 1) & ~(uintptr_t)(alignment - 1);
	uintptr_t leading_excess = aligned_address - base_address;
	uintptr_t trailing_excess = base_address + size + alignment - (aligned_address + size);

	if (leading_excess != 0)
		munmap(base, leading_excess);
	if (trailing_excess != 0)
		munmap((void*)(aligned_address + size), trailing_excess);

	return (void*)aligned_address;
}

void ym_os_release(void* address, size_t size)
{
	if (address == NULL || size == 0)
		return;

	munmap(address, size);
}

#ifndef __APPLE__
/* Calls madvise, retrying once on EAGAIN. Every other failure is ignored:
 * purging is advisory, so a failed madvise only means we keep more pages
 * resident than we wanted; the mapping stays valid either way. */
static void ym_os_madvise_advisory(void* address, size_t size, int advice)
{
	if (madvise(address, size, advice) != 0 && errno == EAGAIN)
		(void)madvise(address, size, advice);
}
#endif

void ym_os_decommit(void* address, size_t size)
{
	size_t page_size = ym_os_page_size();
	(void)page_size; /* only the asserts below use it, and they compile out */

	assert(address != NULL);
	assert(size != 0);
	assert(((uintptr_t)address % page_size) == 0);
	assert((size % page_size) == 0);

#ifdef __APPLE__
	/* Measured on macOS 27 with 64 MiB of touched memory (DESIGN 14.1):
	 * MADV_FREE_REUSABLE drops the physical footprint but not the resident
	 * size, and MADV_DONTNEED drops neither, so decommit remaps the range
	 * with fresh anonymous pages, which drops both. Contents are lost. */
	void* remapped = mmap(address, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	(void)remapped; /* the assert below is the only reader and it compiles out */
	assert(remapped == address);
#else
	ym_os_madvise_advisory(address, size, MADV_DONTNEED);
#endif
}

void ym_os_recommit(void* address, size_t size)
{
	size_t page_size = ym_os_page_size();

	/* Nothing to do on either platform: macOS decommit remaps the range
	 * with fresh pages, and Linux MADV_DONTNEED pages fault back in as
	 * zero pages. The parameters only feed the asserts below, which
	 * compile out in release builds. */
	(void)page_size;
	(void)address;
	(void)size;

	assert(address != NULL);
	assert(size != 0);
	assert(((uintptr_t)address % page_size) == 0);
	assert((size % page_size) == 0);

	/* Nothing to do on either platform: macOS decommit remaps the range
	 * with fresh pages, and Linux MADV_DONTNEED pages fault back in as
	 * zero pages. */
}

uint64_t ym_os_now_nanoseconds(void)
{
	struct timespec timestamp;
	if (clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0)
		return 0;

	return (uint64_t)timestamp.tv_sec * 1000000000ULL + (uint64_t)timestamp.tv_nsec;
}
uint64_t ym_os_now_coarse_nanoseconds(void)
{
#if defined(__APPLE__)
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW_APPROX);
#else
	struct timespec timestamp;
	if (clock_gettime(CLOCK_MONOTONIC_COARSE, &timestamp) != 0)
		return 0;

	return (uint64_t)timestamp.tv_sec * 1000000000ULL + (uint64_t)timestamp.tv_nsec;
#endif
}
