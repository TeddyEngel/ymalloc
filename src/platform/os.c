#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "platform/os.h"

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

uint64_t ym_os_now_nanoseconds(void)
{
	struct timespec timestamp;
	if (clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0)
		return 0;

	return (uint64_t)timestamp.tv_sec * 1000000000ULL + (uint64_t)timestamp.tv_nsec;
}