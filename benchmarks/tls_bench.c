#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

#include "bench_statistics.h"
#include "bench_timing.h"
#include "platform/thread.h"

/* Reads per timed repetition and the number of timed repetitions. Each
 * repetition of a method performs TLS_BENCH_READS reads; the median over
 * TLS_BENCH_REPETITIONS is reported. */
#define TLS_BENCH_READS 100000000
#define TLS_BENCH_REPETITIONS 5
#define TLS_BENCH_METHOD_COUNT 3

/* Method 1: C11 thread-local storage. Excluded from the allocator on macOS
 * because a __thread variable in a dylib can allocate on first access. */
static _Thread_local void* tls_bench_thread_local_value;

/* Method 2: a plain pthread key read through pthread_getspecific. */
static pthread_key_t tls_bench_key;

/* Every read folds into this sink so the loop is not elided. */
static volatile uintptr_t tls_bench_sink;

static double tls_bench_thread_local_repetition(void)
{
	uintptr_t accumulated = 0;
	uint64_t start_nanoseconds = ym_bench_now_nanoseconds();

	for (size_t read_index = 0; read_index < TLS_BENCH_READS; read_index++)
	{
		__asm__ volatile("" ::: "memory");
		accumulated += (uintptr_t)tls_bench_thread_local_value;
	}

	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_nanoseconds;
	tls_bench_sink = accumulated;
	return (double)elapsed_nanoseconds / (double)TLS_BENCH_READS;
}

static double tls_bench_getspecific_repetition(void)
{
	uintptr_t accumulated = 0;
	uint64_t start_nanoseconds = ym_bench_now_nanoseconds();

	for (size_t read_index = 0; read_index < TLS_BENCH_READS; read_index++)
	{
		__asm__ volatile("" ::: "memory");
		accumulated += (uintptr_t)pthread_getspecific(tls_bench_key);
	}

	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_nanoseconds;
	tls_bench_sink = accumulated;
	return (double)elapsed_nanoseconds / (double)TLS_BENCH_READS;
}

static double tls_bench_ym_slot_repetition(void)
{
	uintptr_t accumulated = 0;
	uint64_t start_nanoseconds = ym_bench_now_nanoseconds();

	for (size_t read_index = 0; read_index < TLS_BENCH_READS; read_index++)
	{
		__asm__ volatile("" ::: "memory");
		accumulated += (uintptr_t)ym_thread_slot_get();
	}

	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_nanoseconds;
	tls_bench_sink = accumulated;
	return (double)elapsed_nanoseconds / (double)TLS_BENCH_READS;
}

typedef double (*tls_bench_method_function)(void);

static const char* tls_bench_method_names[TLS_BENCH_METHOD_COUNT] =
{
	"_Thread_local",
	"pthread_getspecific",
	"ym_thread_slot_get"
};

static tls_bench_method_function tls_bench_method_functions[TLS_BENCH_METHOD_COUNT] =
{
	tls_bench_thread_local_repetition,
	tls_bench_getspecific_repetition,
	tls_bench_ym_slot_repetition
};

int main(void)
{
	if (pthread_key_create(&tls_bench_key, NULL) != 0)
	{
		fprintf(stderr, "tls_bench: pthread_key_create failed\n");
		return 1;
	}
	if (ym_thread_slot_initialize(NULL) != 0)
	{
		fprintf(stderr, "tls_bench: ym_thread_slot_initialize failed\n");
		return 1;
	}

	static int benchmark_value_storage;
	void* benchmark_value = &benchmark_value_storage;
	tls_bench_thread_local_value = benchmark_value;
	pthread_setspecific(tls_bench_key, benchmark_value);
	ym_thread_slot_set(benchmark_value);

	ym_bench_request_performance_cores();

	double samples[TLS_BENCH_METHOD_COUNT][TLS_BENCH_REPETITIONS];

	/* One untimed warm-up repetition per method so instruction caches and
	 * the frequency ramp are settled before timing. */
	for (int method_index = 0; method_index < TLS_BENCH_METHOD_COUNT; method_index++)
		tls_bench_method_functions[method_index]();

	/* Timed repetitions alternate between the methods so frequency and
	 * thermal drift cannot favour one of them. */
	for (int repetition_index = 0; repetition_index < TLS_BENCH_REPETITIONS; repetition_index++)
	{
		for (int method_index = 0; method_index < TLS_BENCH_METHOD_COUNT; method_index++)
			samples[method_index][repetition_index] =
				tls_bench_method_functions[method_index]();
	}

	printf("tls_bench: %d reads per repetition, %d repetitions\n",
		TLS_BENCH_READS, TLS_BENCH_REPETITIONS);
	printf("ym_thread_slot_get direct TSD read: %s\n\n",
		ym_thread_slot_is_direct() ? "yes" : "no");

	printf("%-22s %18s %18s %18s\n",
		"method", "median_ns_per_read", "p95_ns_per_read", "minimum_ns_per_read");
	for (int method_index = 0; method_index < TLS_BENCH_METHOD_COUNT; method_index++)
	{
		ym_bench_summary_t summary;
		ym_bench_summarize(samples[method_index], TLS_BENCH_REPETITIONS, &summary);
		printf("%-22s %18.3f %18.3f %18.3f\n",
			tls_bench_method_names[method_index],
			summary.median, summary.percentile_95, summary.minimum);
	}

	return 0;
}