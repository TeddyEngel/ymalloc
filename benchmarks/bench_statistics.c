#include "bench_statistics.h"

/* Sorts samples in place, ascending. Simple insertion sort; the benchmark
 * harness never passes more than 1000 samples. */
static void sort_ascending(double* samples, size_t count)
{
	for (size_t i = 1; i < count; i++)
	{
		double current = samples[i];
		size_t j = i;
		while (j > 0 && samples[j - 1] > current)
		{
			samples[j] = samples[j - 1];
			j--;
		}
		samples[j] = current;
	}
}

int ym_bench_summarize(double* samples, size_t count, ym_bench_summary_t* summary)
{
	if (samples == NULL || summary == NULL)
		return -1;
	if (count == 0)
		return -1;

	sort_ascending(samples, count);

	summary->minimum = samples[0];
	summary->maximum = samples[count - 1];
	summary->median = ym_bench_percentile(samples, count, 50.0);
	summary->percentile_95 = ym_bench_percentile(samples, count, 95.0);

	double sum = 0.0;
	for (size_t i = 0; i < count; i++)
		sum += samples[i];
	summary->mean = sum / (double)count;

	return 0;
}

double ym_bench_percentile(const double* sorted_samples, size_t count, double percentile)
{
	if (sorted_samples == NULL || count == 0)
		return 0.0;
	if (count == 1)
		return sorted_samples[0];
	if (percentile <= 0.0)
		return sorted_samples[0];
	if (percentile >= 100.0)
		return sorted_samples[count - 1];

	double rank = percentile / 100.0 * (double)(count - 1);
	size_t lower_index = (size_t)rank;
	if (lower_index >= count - 1)
		return sorted_samples[count - 1];

	double fraction = rank - (double)lower_index;
	return sorted_samples[lower_index] +
		fraction * (sorted_samples[lower_index + 1] - sorted_samples[lower_index]);
}