# Slab Allocator

A slab allocator implementation in C, based on [Jeff Bonwick's original design](https://www.usenix.org/legacy/publications/library/proceedings/bos94/bonwick.html) from SunOS 5.4.

## What is a Slab Allocator?

A slab allocator is a memory management mechanism that pre-allocates fixed-size memory chunks ("slabs") for objects of a specific size. Benefits include:

- **Zero fragmentation** for same-size allocations
- **O(1) allocation and free** via freelist
- **Cache efficiency** through object reuse and memory locality
- **Constructor/destructor support** for pre-initialized objects

## Building

```bash
./build.sh
```

## Running Tests

```bash
./run_tests.sh
```

61 unit tests covering slab creation, allocation, freeing, alignment, and constructor/destructor behavior.

## Running Benchmarks

```bash
./benchmarks/run_benchmark.sh [iterations]
```

Requires `gnuplot` for graph generation:
- macOS: `brew install gnuplot`
- Linux: `apt install gnuplot`

## API

```c
#include "slab_cache.h"

// Create a cache for 64-byte objects
slab_cache_t* cache = slab_cache_create("my_cache", 4096, 64, 0, NULL, NULL);

// Allocate an object
void* obj = slab_cache_alloc(cache);

// Free an object
slab_cache_free(cache, obj);

// Destroy the cache
slab_cache_destroy(cache);
```

### With Constructor/Destructor

```c
void my_ctor(void* obj, size_t size) {
    memset(obj, 0, size);
}

void my_dtor(void* obj, size_t size) {
    // cleanup
}

slab_cache_t* cache = slab_cache_create("my_cache", 4096, 64, 0, my_ctor, my_dtor);
```

### With Alignment

```c
// 64-byte aligned objects
slab_cache_t* cache = slab_cache_create("aligned_cache", 4096, 32, 64, NULL, NULL);
```

## Benchmark Results

**Test Machine:** iMac 2020, Intel Core i9 (10-core, 3.6 GHz), 32 GB DDR4

**Iterations:** 100,000 per test

### Allocation Throughput (ops/sec) — Warm Cache

| Object Size | malloc | slab | Winner |
|-------------|--------|------|--------|
| 16 bytes | 44,267,375 | 58,377,116 | **slab 1.32x** |
| 32 bytes | 47,370,914 | 57,208,238 | **slab 1.21x** |
| 64 bytes | 44,267,375 | 58,377,116 | **slab 1.32x** |
| 128 bytes | 29,779,631 | 63,451,777 | **slab 2.13x** |
| 256 bytes | 26,497,085 | 33,852,404 | **slab 1.28x** |
| 512 bytes | 22,016,733 | 35,273,369 | **slab 1.60x** |
| 1024 bytes | 21,137,180 | 36,563,071 | **slab 1.73x** |

### Free Throughput (ops/sec) — Warm Cache

| Object Size | malloc | slab | Winner |
|-------------|--------|------|--------|
| 16 bytes | 52,603,893 | 208,333,333 | **slab 3.96x** |
| 32 bytes | 37,453,184 | 196,850,394 | **slab 5.26x** |
| 64 bytes | 32,808,399 | 198,019,802 | **slab 6.04x** |
| 128 bytes | 22,624,434 | 198,412,698 | **slab 8.77x** |
| 256 bytes | 12,165,450 | 149,925,037 | **slab 12.32x** |
| 512 bytes | 3,182,180 | 176,678,445 | **slab 55.52x** |
| 1024 bytes | 14,144,272 | 155,279,503 | **slab 10.98x** |

### Alloc/Free Cycle Throughput (ops/sec) — Warm Cache

| Object Size | malloc | slab | Winner |
|-------------|--------|------|--------|
| 16 bytes | 55,355,660 | 126,662,445 | **slab 2.29x** |
| 32 bytes | 43,917,435 | 83,160,083 | **slab 1.89x** |
| 64 bytes | 39,393,343 | 91,869,545 | **slab 2.33x** |
| 128 bytes | 19,531,250 | 96,061,479 | **slab 4.92x** |
| 256 bytes | 19,657,952 | 55,447,741 | **slab 2.82x** |
| 512 bytes | 4,950,005 | 57,487,784 | **slab 11.61x** |
| 1024 bytes | 14,270,425 | 62,015,504 | **slab 4.35x** |

### Key Observations

1. **Slab wins allocation for ALL sizes** — 1.2x to 2.1x faster across 16B-1024B
2. **Slab dominates freeing** — 4-56x faster across all sizes due to O(1) freelist operations
3. **Scaled slab/batch sizing** — Multi-page slabs (up to 16 pages) and batched allocation (up to 8 slabs) minimize grow overhead
4. **Alloc/free cycles favor slab across all sizes** — From 1.89x (32B) to 11.6x (512B) faster
5. **Best use case** — Any fixed-size object allocation, especially high-frequency alloc/free patterns

### Cold vs Warm Cache

Cold cache results show similar patterns but with higher variance due to page faults and cache misses on first access.

## License

MIT
