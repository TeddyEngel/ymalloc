#include "slab_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>

#define PAGE_SIZE 4096
#define WARMUP_ITERATIONS 1000

typedef struct benchmark_result_s
{
    const char* allocator;
    const char* operation;
    const char* cache_state;
    size_t object_size;
    size_t iterations;
    double time_ns;
    double ops_per_sec;
    long peak_rss_kb;
    double fragmentation_ratio;
} benchmark_result_t;

static long get_peak_rss_kb(void)
{
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return usage.ru_maxrss / 1024;
#else
    return usage.ru_maxrss;
#endif
}

static double get_time_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static void print_csv_header(void)
{
    printf("allocator,operation,cache_state,object_size,iterations,time_ns,ops_per_sec,peak_rss_kb,fragmentation_ratio\n");
}

static void print_result(benchmark_result_t* result)
{
    printf("%s,%s,%s,%zu,%zu,%.0f,%.0f,%ld,%.4f\n",
           result->allocator,
           result->operation,
           result->cache_state,
           result->object_size,
           result->iterations,
           result->time_ns,
           result->ops_per_sec,
           result->peak_rss_kb,
           result->fragmentation_ratio);
}

static void benchmark_malloc_alloc(size_t object_size, size_t iterations, const char* cache_state)
{
    void** pointers = malloc(iterations * sizeof(void*));
    long rss_before = get_peak_rss_kb();

    double start = get_time_ns();
    for (size_t i = 0; i < iterations; i++)
        pointers[i] = malloc(object_size);
    double end = get_time_ns();

    long rss_after = get_peak_rss_kb();
    size_t allocated_bytes = iterations * object_size;
    size_t rss_delta_bytes = (rss_after - rss_before) * 1024;
    double fragmentation = rss_delta_bytes > 0 ? (double)rss_delta_bytes / allocated_bytes : 1.0;

    benchmark_result_t result = {
        .allocator = "malloc",
        .operation = "alloc",
        .cache_state = cache_state,
        .object_size = object_size,
        .iterations = iterations,
        .time_ns = end - start,
        .ops_per_sec = iterations / ((end - start) / 1e9),
        .peak_rss_kb = rss_after,
        .fragmentation_ratio = fragmentation
    };
    print_result(&result);

    for (size_t i = 0; i < iterations; i++)
        free(pointers[i]);
    free(pointers);
}

static void benchmark_malloc_free(size_t object_size, size_t iterations, const char* cache_state)
{
    void** pointers = malloc(iterations * sizeof(void*));
    for (size_t i = 0; i < iterations; i++)
        pointers[i] = malloc(object_size);

    double start = get_time_ns();
    for (size_t i = 0; i < iterations; i++)
        free(pointers[i]);
    double end = get_time_ns();

    benchmark_result_t result = {
        .allocator = "malloc",
        .operation = "free",
        .cache_state = cache_state,
        .object_size = object_size,
        .iterations = iterations,
        .time_ns = end - start,
        .ops_per_sec = iterations / ((end - start) / 1e9),
        .peak_rss_kb = get_peak_rss_kb(),
        .fragmentation_ratio = 0.0
    };
    print_result(&result);

    free(pointers);
}

static void benchmark_malloc_cycle(size_t object_size, size_t iterations, const char* cache_state)
{
    void** pointers = malloc(iterations * sizeof(void*));

    double start = get_time_ns();
    for (size_t i = 0; i < iterations; i++)
        pointers[i] = malloc(object_size);
    for (size_t i = 0; i < iterations; i++)
        free(pointers[i]);
    double end = get_time_ns();

    benchmark_result_t result = {
        .allocator = "malloc",
        .operation = "alloc_free_cycle",
        .cache_state = cache_state,
        .object_size = object_size,
        .iterations = iterations,
        .time_ns = end - start,
        .ops_per_sec = (iterations * 2) / ((end - start) / 1e9),
        .peak_rss_kb = get_peak_rss_kb(),
        .fragmentation_ratio = 0.0
    };
    print_result(&result);

    free(pointers);
}

static void benchmark_slab_alloc(size_t object_size, size_t iterations, const char* cache_state)
{
    slab_cache_t* cache = slab_cache_create("bench_cache", PAGE_SIZE, object_size, 0, NULL, NULL);
    void** pointers = malloc(iterations * sizeof(void*));
    long rss_before = get_peak_rss_kb();

    double start = get_time_ns();
    for (size_t i = 0; i < iterations; i++)
        pointers[i] = slab_cache_alloc(cache);
    double end = get_time_ns();

    long rss_after = get_peak_rss_kb();
    size_t allocated_bytes = iterations * object_size;
    size_t rss_delta_bytes = (rss_after - rss_before) * 1024;
    double fragmentation = rss_delta_bytes > 0 ? (double)rss_delta_bytes / allocated_bytes : 1.0;

    benchmark_result_t result = {
        .allocator = "slab",
        .operation = "alloc",
        .cache_state = cache_state,
        .object_size = object_size,
        .iterations = iterations,
        .time_ns = end - start,
        .ops_per_sec = iterations / ((end - start) / 1e9),
        .peak_rss_kb = rss_after,
        .fragmentation_ratio = fragmentation
    };
    print_result(&result);

    for (size_t i = 0; i < iterations; i++)
        slab_cache_free(cache, pointers[i]);
    free(pointers);
    slab_cache_destroy(cache);
}

static void benchmark_slab_free(size_t object_size, size_t iterations, const char* cache_state)
{
    slab_cache_t* cache = slab_cache_create("bench_cache", PAGE_SIZE, object_size, 0, NULL, NULL);
    void** pointers = malloc(iterations * sizeof(void*));
    for (size_t i = 0; i < iterations; i++)
        pointers[i] = slab_cache_alloc(cache);

    double start = get_time_ns();
    for (size_t i = 0; i < iterations; i++)
        slab_cache_free(cache, pointers[i]);
    double end = get_time_ns();

    benchmark_result_t result = {
        .allocator = "slab",
        .operation = "free",
        .cache_state = cache_state,
        .object_size = object_size,
        .iterations = iterations,
        .time_ns = end - start,
        .ops_per_sec = iterations / ((end - start) / 1e9),
        .peak_rss_kb = get_peak_rss_kb(),
        .fragmentation_ratio = 0.0
    };
    print_result(&result);

    free(pointers);
    slab_cache_destroy(cache);
}

static void benchmark_slab_cycle(size_t object_size, size_t iterations, const char* cache_state)
{
    slab_cache_t* cache = slab_cache_create("bench_cache", PAGE_SIZE, object_size, 0, NULL, NULL);
    void** pointers = malloc(iterations * sizeof(void*));

    double start = get_time_ns();
    for (size_t i = 0; i < iterations; i++)
        pointers[i] = slab_cache_alloc(cache);
    for (size_t i = 0; i < iterations; i++)
        slab_cache_free(cache, pointers[i]);
    double end = get_time_ns();

    benchmark_result_t result = {
        .allocator = "slab",
        .operation = "alloc_free_cycle",
        .cache_state = cache_state,
        .object_size = object_size,
        .iterations = iterations,
        .time_ns = end - start,
        .ops_per_sec = (iterations * 2) / ((end - start) / 1e9),
        .peak_rss_kb = get_peak_rss_kb(),
        .fragmentation_ratio = 0.0
    };
    print_result(&result);

    free(pointers);
    slab_cache_destroy(cache);
}

static void warmup_allocator(void)
{
    void** pointers = malloc(WARMUP_ITERATIONS * sizeof(void*));
    for (size_t i = 0; i < WARMUP_ITERATIONS; i++)
        pointers[i] = malloc(64);
    for (size_t i = 0; i < WARMUP_ITERATIONS; i++)
        free(pointers[i]);
    free(pointers);

    slab_cache_t* cache = slab_cache_create("warmup", PAGE_SIZE, 64, 0, NULL, NULL);
    pointers = malloc(WARMUP_ITERATIONS * sizeof(void*));
    for (size_t i = 0; i < WARMUP_ITERATIONS; i++)
        pointers[i] = slab_cache_alloc(cache);
    for (size_t i = 0; i < WARMUP_ITERATIONS; i++)
        slab_cache_free(cache, pointers[i]);
    free(pointers);
    slab_cache_destroy(cache);
}

static void run_benchmarks_for_size(size_t object_size, size_t iterations, const char* cache_state)
{
    benchmark_malloc_alloc(object_size, iterations, cache_state);
    benchmark_slab_alloc(object_size, iterations, cache_state);

    benchmark_malloc_free(object_size, iterations, cache_state);
    benchmark_slab_free(object_size, iterations, cache_state);

    benchmark_malloc_cycle(object_size, iterations, cache_state);
    benchmark_slab_cycle(object_size, iterations, cache_state);
}

int main(int argc, char* argv[])
{
    size_t iterations = 100000;
    if (argc > 1)
        iterations = (size_t)atol(argv[1]);

    size_t object_sizes[] = {16, 32, 64, 128, 256, 512, 1024};
    size_t num_sizes = sizeof(object_sizes) / sizeof(object_sizes[0]);

    print_csv_header();

    for (size_t i = 0; i < num_sizes; i++)
        run_benchmarks_for_size(object_sizes[i], iterations, "cold");

    warmup_allocator();

    for (size_t i = 0; i < num_sizes; i++)
        run_benchmarks_for_size(object_sizes[i], iterations, "warm");

    return 0;
}
