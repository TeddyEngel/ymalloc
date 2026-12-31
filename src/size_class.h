#ifndef YM_SIZE_CLASS_H
#define YM_SIZE_CLASS_H

#include <stddef.h>
#include <stdint.h>

#include "ym_common.h"

/* Number of small size classes, 8 bytes up to YM_SMALL_SIZE_MAXIMUM. These
 * are the classes served from single 64 KiB slabs. */
#define YM_SMALL_CLASS_COUNT 33

/* Largest request served by a small class. */
#define YM_SMALL_SIZE_MAXIMUM 8192

/* Largest request served by any size class. */
#define YM_MEDIUM_SIZE_MAXIMUM 262144

/* Total number of size classes: small classes plus 20 medium classes, four
 * per power of two above 8192. */
#define YM_SIZE_CLASS_COUNT 53

/* Requests up to this size resolve through the direct table. */
#define YM_DIRECT_SIZE_MAXIMUM 1024

/* Entries of the direct table, (1024 + 7) / 8 + 1. */
#define YM_DIRECT_COUNT 129

/* Size of every class in bytes, index 0 to YM_SIZE_CLASS_COUNT - 1.
 * 8, 16, 32, 48, ..., 8192, then the medium classes 10240 up to
 * YM_MEDIUM_SIZE_MAXIMUM. Every class of 16 bytes or more is a multiple
 * of 16. */
extern const uint32_t ym_size_class_sizes[YM_SIZE_CLASS_COUNT];

/* Direct lookup for sizes up to YM_DIRECT_SIZE_MAXIMUM. Index (size + 7) >> 3
 * gives the entry for a request of that size; entry i covers sizes 8 * i - 7
 * through 8 * i and holds the smallest class that fits 8 * i bytes. Entry 0
 * (size 0) holds class 0. */
extern const uint8_t ym_direct_class[YM_DIRECT_COUNT];

/* Contiguous range of direct-table indices that map to each class. The
 * indices i with ym_direct_class[i] == class_index are contiguous, so a
 * class owns [ym_direct_first_index[class_index], ym_direct_last_index[
 * class_index]]. Classes whose size is above YM_DIRECT_SIZE_MAXIMUM have
 * no direct entries and carry the empty range first = 1, last = 0. */
extern const uint8_t ym_direct_first_index[YM_SMALL_CLASS_COUNT];
extern const uint8_t ym_direct_last_index[YM_SMALL_CLASS_COUNT];

/* Class index for YM_DIRECT_SIZE_MAXIMUM < size <= YM_MEDIUM_SIZE_MAXIMUM,
 * computed from the highest set bit: four classes per power of two.
 * Asserts outside that range. */
unsigned ym_size_class_of_large(size_t size);

/* Class index for 0 < size <= YM_MEDIUM_SIZE_MAXIMUM. Size 0 is treated as
 * 1. Undefined above YM_MEDIUM_SIZE_MAXIMUM. */
YM_INLINE unsigned ym_size_class_of(size_t size)
{
	if (size == 0)
		size = 1;
	if (size <= YM_DIRECT_SIZE_MAXIMUM)
		return ym_direct_class[(size + 7) >> 3];
	return ym_size_class_of_large(size);
}

/* Size in bytes of the class with the given index. */
YM_INLINE size_t ym_size_class_size(unsigned class_index)
{
	return ym_size_class_sizes[class_index];
}

#endif