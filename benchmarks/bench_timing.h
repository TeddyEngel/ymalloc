#ifndef YM_BENCH_TIMING_H
#define YM_BENCH_TIMING_H

#include <stdint.h>

/* Monotonic nanoseconds. macOS: clock_gettime_nsec_np(CLOCK_UPTIME_RAW).
 * Others: clock_gettime(CLOCK_MONOTONIC). */
uint64_t ym_bench_now_nanoseconds(void);

/* Peak resident set size in KiB (getrusage; ru_maxrss is bytes on macOS,
 * KiB on Linux). Returns -1 on failure. */
long ym_bench_peak_rss_kilobytes(void);

/* Current resident set size in KiB (macOS: task_info with
 * MACH_TASK_BASIC_INFO; Linux: /proc/self/statm times the page size).
 * Returns -1 on failure. */
long ym_bench_current_rss_kilobytes(void);

/* Ask the scheduler for performance cores: on Apple
 * pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); no-op
 * elsewhere. Returns 0 on success, -1 on failure. */
int ym_bench_request_performance_cores(void);

#endif /* YM_BENCH_TIMING_H */