#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "bench_timing.h"

#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>

#ifdef __APPLE__
#include <mach/mach.h>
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

long ym_bench_current_rss_kilobytes(void)
{
#ifdef __APPLE__
	mach_task_basic_info_data_t task_info_data;
	mach_msg_type_number_t info_count = MACH_TASK_BASIC_INFO_COUNT;
	kern_return_t result = task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
		(task_info_t)&task_info_data, &info_count);
	if (result != KERN_SUCCESS)
		return -1;

	return (long)(task_info_data.resident_size / 1024);
#else
	FILE* statm_file;
	long total_pages;
	long resident_pages;
	long page_size;
	int scanned;

	statm_file = fopen("/proc/self/statm", "r");
	if (statm_file == NULL)
		return -1;

	scanned = fscanf(statm_file, "%ld %ld", &total_pages, &resident_pages);
	fclose(statm_file);
	if (scanned != 2)
		return -1;

	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		return -1;

	return (long)(resident_pages * page_size / 1024);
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