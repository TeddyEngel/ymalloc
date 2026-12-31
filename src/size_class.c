#include "size_class.h"

#include <assert.h>
#include <stdint.h>

const uint32_t ym_size_class_sizes[YM_SIZE_CLASS_COUNT] =
{
	     8,    16,    32,    48,    64,    80,    96,   112,
	   128,   160,   192,   224,   256,   320,   384,   448,
	   512,   640,   768,   896,  1024,  1280,  1536,  1792,
	  2048,  2560,  3072,  3584,  4096,  5120,  6144,  7168,
	  8192, 10240, 12288, 14336, 16384, 20480, 24576, 28672,
	 32768, 40960, 49152, 57344, 65536, 81920, 98304, 114688,
	131072, 163840, 196608, 229376, 262144,
};

/* Direct lookup for sizes up to YM_DIRECT_SIZE_MAXIMUM (1024 bytes).
 * Entry i covers request sizes 8 * i - 7 through 8 * i. Entry 0 (size 0)
 * is class 0. Every other entry holds the index of the smallest class
 * whose size is at least 8 * i, so every request in the entry's range fits
 * that class and no smaller class fits. For example entry 2 (sizes 9 to 16)
 * is class 1 (16 bytes) and entry 3 (sizes 17 to 24) is class 2 (32 bytes).
 * Generated from ym_size_class_sizes; do not edit by hand. */
const uint8_t ym_direct_class[YM_DIRECT_COUNT] =
{
	  0,  0,  1,  2,  2,  3,  3,  4,  4,  5,  5,  6,  6,  7,  7,  8,
	  8,  9,  9,  9,  9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12,
	 12, 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14,
	 14, 15, 15, 15, 15, 15, 15, 15, 15, 16, 16, 16, 16, 16, 16, 16,
	 16, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
	 17, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18,
	 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
	 19, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
	 20,
};

/* Contiguous range of direct-table indices per class, derived from
 * ym_direct_class above; do not edit by hand. Classes above the direct
 * limit (size > YM_DIRECT_SIZE_MAXIMUM) have the empty range 1..0. */
const uint8_t ym_direct_first_index[YM_SMALL_CLASS_COUNT] =
{
	  0,   2,   3,   5,   7,   9,  11,  13,  15,  17,  21,  25,  29,  33,  41,  49,
	 57,  65,  81,  97, 113,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,
	  1,
};

const uint8_t ym_direct_last_index[YM_SMALL_CLASS_COUNT] =
{
	  1,   2,   4,   6,   8,  10,  12,  14,  16,  20,  24,  28,  32,  40,  48,  56,
	 64,  80,  96, 112, 128,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
	  0,
};

unsigned ym_size_class_of_large(size_t size)
{
	assert(size > YM_DIRECT_SIZE_MAXIMUM);
	assert(size <= YM_MEDIUM_SIZE_MAXIMUM);

	/* Four classes per power of two: the classes in (2^b, 2^(b+1)] are
	 * 2^b * {1.25, 1.5, 1.75, 2}. Subtracting one puts the highest set
	 * bit on the last byte a request can actually touch. */
	uint64_t value = (uint64_t)size - 1;
	unsigned highest_bit = 63 - (unsigned)__builtin_clzll(value);
	uint64_t power_of_two = (uint64_t)1 << highest_bit;
	unsigned quarter = (unsigned)((value - power_of_two) >> (highest_bit - 2));

	/* Class 21 is 1280 = 1024 * 1.25 and every power of two above 1024
	 * owns four classes, so the base index moves by four per bit.
	 * size > 1024 guarantees highest_bit >= 10 and quarter < 4, and
	 * size <= YM_MEDIUM_SIZE_MAXIMUM keeps the result at or below class
	 * YM_SIZE_CLASS_COUNT - 1. */
	return 21 + (highest_bit - 10) * 4 + quarter;
}