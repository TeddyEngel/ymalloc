#include "unity/unity.h"

#include "bench_statistics.h"
#include "bench_timing.h"

#include <stdint.h>

void test_Summarize_NullSamples_ReturnsError(void)
{
	/* Arrange */
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(NULL, 5, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_Summarize_ZeroCount_ReturnsError(void)
{
	/* Arrange */
	double samples[1] = { 1.0 };
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(samples, 0, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_Summarize_SingleSample_AllFieldsEqualSample(void)
{
	/* Arrange */
	double samples[1] = { 7.5 };
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(samples, 1, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(0, result);
	TEST_ASSERT_EQUAL_DOUBLE(7.5, summary.minimum);
	TEST_ASSERT_EQUAL_DOUBLE(7.5, summary.median);
	TEST_ASSERT_EQUAL_DOUBLE(7.5, summary.percentile_95);
	TEST_ASSERT_EQUAL_DOUBLE(7.5, summary.maximum);
	TEST_ASSERT_EQUAL_DOUBLE(7.5, summary.mean);
}

void test_Summarize_OddCount_MedianIsMiddleValue(void)
{
	/* Arrange */
	double samples[3] = { 5.0, 1.0, 3.0 };
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(samples, 3, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(0, result);
	TEST_ASSERT_EQUAL_DOUBLE(3.0, summary.median);
}

void test_Summarize_EvenCount_MedianIsAverageOfMiddleValues(void)
{
	/* Arrange */
	double samples[4] = { 4.0, 1.0, 3.0, 2.0 };
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(samples, 4, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(0, result);
	TEST_ASSERT_DOUBLE_WITHIN(1e-9, 2.5, summary.median);
}

void test_Summarize_UnsortedInput_SortsSamplesAscending(void)
{
	/* Arrange */
	double samples[3] = { 3.0, 1.0, 2.0 };
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(samples, 3, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(0, result);
	TEST_ASSERT_EQUAL_DOUBLE(1.0, samples[0]);
	TEST_ASSERT_EQUAL_DOUBLE(2.0, samples[1]);
	TEST_ASSERT_EQUAL_DOUBLE(3.0, samples[2]);
}

void test_Summarize_TenSamples_Percentile95Interpolated(void)
{
	/* Arrange */
	double samples[10] = { 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0 };
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(samples, 10, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(0, result);
	/* rank = 0.95 * 9 = 8.55, between samples[8] = 9 and samples[9] = 10 */
	TEST_ASSERT_DOUBLE_WITHIN(1e-9, 9.55, summary.percentile_95);
}

void test_Summarize_Samples_MeanMinimumMaximumCorrect(void)
{
	/* Arrange */
	double samples[4] = { 1.0, 2.0, 3.0, 4.0 };
	ym_bench_summary_t summary;

	/* Act */
	int result = ym_bench_summarize(samples, 4, &summary);

	/* Assert */
	TEST_ASSERT_EQUAL_INT(0, result);
	TEST_ASSERT_EQUAL_DOUBLE(1.0, summary.minimum);
	TEST_ASSERT_EQUAL_DOUBLE(4.0, summary.maximum);
	TEST_ASSERT_DOUBLE_WITHIN(1e-9, 2.5, summary.mean);
}

void test_Percentile_ZeroAndHundred_ReturnMinimumAndMaximum(void)
{
	/* Arrange */
	const double sorted_samples[4] = { 2.0, 4.0, 6.0, 8.0 };

	/* Act */
	double minimum = ym_bench_percentile(sorted_samples, 4, 0.0);
	double maximum = ym_bench_percentile(sorted_samples, 4, 100.0);

	/* Assert */
	TEST_ASSERT_EQUAL_DOUBLE(2.0, minimum);
	TEST_ASSERT_EQUAL_DOUBLE(8.0, maximum);
}

void test_NowNanoseconds_TwoCalls_AreMonotonic(void)
{
	/* Arrange */
	uint64_t first_call = ym_bench_now_nanoseconds();

	/* Act */
	uint64_t second_call = ym_bench_now_nanoseconds();

	/* Assert */
	TEST_ASSERT_GREATER_OR_EQUAL_UINT64(first_call, second_call);
}

void test_PeakRssKilobytes_Always_ReturnsPositive(void)
{
	/* Act */
	long peak_resident_set = ym_bench_peak_rss_kilobytes();

	/* Assert */
	TEST_ASSERT_GREATER_THAN_INT(0, (int)peak_resident_set);
}

void test_CurrentRssKilobytes_Always_ReturnsPositive(void)
{
	/* Act */
	long current_resident_set = ym_bench_current_rss_kilobytes();

	/* Assert */
	TEST_ASSERT_GREATER_THAN_INT(0, (int)current_resident_set);
}

void run_bench_statistics_tests(void)
{
	RUN_TEST(test_Summarize_NullSamples_ReturnsError);
	RUN_TEST(test_Summarize_ZeroCount_ReturnsError);
	RUN_TEST(test_Summarize_SingleSample_AllFieldsEqualSample);
	RUN_TEST(test_Summarize_OddCount_MedianIsMiddleValue);
	RUN_TEST(test_Summarize_EvenCount_MedianIsAverageOfMiddleValues);
	RUN_TEST(test_Summarize_UnsortedInput_SortsSamplesAscending);
	RUN_TEST(test_Summarize_TenSamples_Percentile95Interpolated);
	RUN_TEST(test_Summarize_Samples_MeanMinimumMaximumCorrect);
	RUN_TEST(test_Percentile_ZeroAndHundred_ReturnMinimumAndMaximum);
	RUN_TEST(test_NowNanoseconds_TwoCalls_AreMonotonic);
	RUN_TEST(test_PeakRssKilobytes_Always_ReturnsPositive);
	RUN_TEST(test_CurrentRssKilobytes_Always_ReturnsPositive);
}