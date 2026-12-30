#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "bench_timing.h"

#include <stdint.h>
#include <time.h>
#include <sys/resource.h>

#ifdef __APPLE__
#include <pthread.h>
#include <sys/qos.h>
#endif

uint64_t ym_bench_now_nanoseconds(void)
{
#ifdef __APPLE__
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
	struct timespec timestamp;
	clock_gettime(CLOCK_MONOTONIC, &timestamp);
	return (uint64_t)timestamp.tv_sec * 1000000000ULL + (uint64_t)timestamp.tv_nsec;
#endif
}

long ym_bench_peak_rss_kilobytes(void)
{
	struct rusage usage;
	if (getrusage(RUSAGE_SELF, &usage) != 0)
		return -1;

#ifdef __APPLE__
	/* macOS reports ru_maxrss in bytes. */
	return (long)(usage.ru_maxrss / 1024);
#else
	/* Linux reports ru_maxrss in kibibytes. */
	return (long)usage.ru_maxrss;
#endif
}

int ym_bench_request_performance_cores(void)
{
#ifdef __APPLE__
	if (pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) != 0)
		return -1;
#endif
	return 0;
}