#ifndef YM_BENCH_STATISTICS_H
#define YM_BENCH_STATISTICS_H

#include <stddef.h>

typedef struct ym_bench_summary_s
{
	double minimum;
	double median;
	double percentile_95;
	double maximum;
	double mean;
} ym_bench_summary_t;

/* Sorts samples in place (ascending, simple insertion sort is fine;
 * count <= 1000). Returns 0 on success, -1 if samples or summary is NULL
 * or count is 0. */
int ym_bench_summarize(double* samples, size_t count, ym_bench_summary_t* summary);

/* Linear-interpolated percentile on an ascending-sorted array, percentile
 * in [0, 100]. rank = percentile / 100 * (count - 1); interpolate between
 * floor(rank) and ceil(rank). */
double ym_bench_percentile(const double* sorted_samples, size_t count, double percentile);

#endif /* YM_BENCH_STATISTICS_H */