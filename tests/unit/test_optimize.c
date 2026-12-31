#include "optimize.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "replay.h"
#include "size_class.h"
#include "trace_file.h"
#include "trace_generate.h"
#include "unity/unity.h"

/* Tests for the size histogram and class optimizer (docs/DESIGN.md 13.5) and
 * the per-class strategy statistics (docs/DESIGN.md 13.6). */

#define YM_OPTIMIZE_TEST_SLAB_SIZE 65536
#define YM_OPTIMIZE_TEST_TRACE_OPERATIONS 20000
#define YM_OPTIMIZE_POWER_OF_TWO_CLASS_COUNT_TEST 16

static ym_size_histogram_t make_histogram(const uint64_t* sizes, const uint64_t* counts,
                                          size_t count)
{
	ym_size_histogram_t histogram;
	histogram.sizes = (uint64_t*) malloc(count * sizeof(*histogram.sizes));
	histogram.counts = (uint64_t*) malloc(count * sizeof(*histogram.counts));
	histogram.count = count;
	histogram.granularity = 0;
	for (size_t index = 0; index < count; index++)
	{
		histogram.sizes[index] = sizes[index];
		histogram.counts[index] = counts[index];
	}
	return histogram;
}

static uint32_t count_bits(uint32_t value)
{
	uint32_t bits = 0;
	while (value != 0)
	{
		bits += value & 1u;
		value >>= 1;
	}
	return bits;
}

void test_SizeHistogramFinalize_MixedSizes_RoundsAndMerges(void)
{
	/* Arrange */
	const uint64_t sizes[] = {1, 5, 8, 9, 16, 17};
	const uint64_t counts[] = {1, 1, 1, 1, 1, 1};
	ym_size_histogram_t histogram = make_histogram(sizes, counts, 6);

	/* Act */
	int result = ym_size_histogram_finalize(&histogram);

	/* Assert */
	TEST_ASSERT_TRUE(result == 0);
	TEST_ASSERT_TRUE(histogram.count == 3);
	TEST_ASSERT_TRUE(histogram.sizes[0] == 8);
	TEST_ASSERT_TRUE(histogram.sizes[1] == 16);
	TEST_ASSERT_TRUE(histogram.sizes[2] == 32);
	TEST_ASSERT_TRUE(histogram.counts[0] == 3);
	TEST_ASSERT_TRUE(histogram.counts[1] == 2);
	TEST_ASSERT_TRUE(histogram.counts[2] == 1);
	TEST_ASSERT_TRUE(histogram.granularity == 16);
	ym_size_histogram_destroy(&histogram);
}

void test_ClassesWaste_HandComputedCase_MatchesFormula(void)
{
	/* Arrange */
	const uint64_t sizes[] = {16, 48};
	const uint64_t counts[] = {10, 2};
	ym_size_histogram_t histogram = make_histogram(sizes, counts, 2);
	const uint64_t classes[] = {64};

	/* Act */
	double waste = ym_classes_waste(&histogram, classes, 1, YM_OPTIMIZE_TEST_SLAB_SIZE);

	/* Assert */
	/* internal = 10 * 48 + 2 * 16 = 512; span(64) = 65536, tail 0. */
	TEST_ASSERT_TRUE(waste == 512.0);
	ym_size_histogram_destroy(&histogram);
}

void test_OptimizeClasses_SmallHistogram_MatchesBruteForce(void)
{
	/* Arrange */
	srand(20261231);

	for (int round = 0; round < 8; round++)
	{
		uint64_t sizes[8];
		uint64_t counts[8];

		/* Eight distinct sizes in 16..1024 step 16, ascending. */
		uint32_t picked = 0;
		for (int size_index = 0; size_index < 8; size_index++)
		{
			uint32_t grid_index;
			do
			{
				grid_index = (uint32_t) (rand() % 64);
			} while (picked & (1u << grid_index));
			picked |= 1u << grid_index;
			sizes[size_index] = 16 * (uint64_t) (grid_index + 1);
			counts[size_index] = 1 + (uint64_t) (rand() % 100);
		}
		for (int left = 0; left < 8; left++)
		{
			for (int right = left + 1; right < 8; right++)
			{
				if (sizes[left] > sizes[right])
				{
					uint64_t swap = sizes[left];
					sizes[left] = sizes[right];
					sizes[right] = swap;
					uint64_t count_swap = counts[left];
					counts[left] = counts[right];
					counts[right] = count_swap;
				}
			}
		}

		ym_size_histogram_t histogram = make_histogram(sizes, counts, 8);

		for (size_t class_limit = 1; class_limit <= 4; class_limit++)
		{
			/* Brute force: every subset of at most class_limit sizes that
			 * contains the largest size. */
			double best_waste = INFINITY;
			for (uint32_t mask = 0; mask < 256; mask++)
			{
				if ((mask & 0x80u) == 0)
					continue;
				if (count_bits(mask) > class_limit)
					continue;
				uint64_t subset_classes[4];
				size_t subset_count = 0;
				for (int bit = 0; bit < 8; bit++)
				{
					if (mask & (1u << bit))
						subset_classes[subset_count++] = sizes[bit];
				}
				double waste = ym_classes_waste(&histogram, subset_classes, subset_count,
				                                YM_OPTIMIZE_TEST_SLAB_SIZE);
				if (waste < best_waste)
					best_waste = waste;
			}

			/* Act */
			uint64_t classes[4];
			size_t class_count = ym_optimize_classes(&histogram, class_limit,
			                                         YM_OPTIMIZE_TEST_SLAB_SIZE, classes);
			double dp_waste = ym_classes_waste(&histogram, classes, class_count,
			                                   YM_OPTIMIZE_TEST_SLAB_SIZE);

			/* Assert */
			TEST_ASSERT_TRUE(class_count <= class_limit);
			TEST_ASSERT_TRUE(fabs(dp_waste - best_waste) <= 1e-6 * fabs(best_waste));
		}

		ym_size_histogram_destroy(&histogram);
	}
}

void test_OptimizeClasses_FewerSizesThanLimit_ReturnsAllSizes(void)
{
	/* Arrange */
	const uint64_t sizes[] = {16, 64, 1024};
	const uint64_t counts[] = {5, 3, 1};
	ym_size_histogram_t histogram = make_histogram(sizes, counts, 3);
	uint64_t classes[8];

	/* Act */
	size_t class_count = ym_optimize_classes(&histogram, 5, YM_OPTIMIZE_TEST_SLAB_SIZE,
	                                         classes);

	/* Assert */
	TEST_ASSERT_TRUE(class_count == 3);
	TEST_ASSERT_TRUE(classes[0] == 16);
	TEST_ASSERT_TRUE(classes[1] == 64);
	TEST_ASSERT_TRUE(classes[2] == 1024);
	ym_size_histogram_destroy(&histogram);
}

void test_OptimizeClasses_GeneratedTraces_Dp16BeatsPowerOfTwo(void)
{
	/* Arrange */
	static const char* kinds[] = {"uniform", "bimodal", "webserver", "producer_consumer"};
	uint64_t power_of_two_classes[YM_OPTIMIZE_POWER_OF_TWO_CLASS_COUNT_TEST];
	uint64_t class_size = 8;
	for (size_t index = 0; index < YM_OPTIMIZE_POWER_OF_TWO_CLASS_COUNT_TEST; index++)
	{
		power_of_two_classes[index] = class_size;
		class_size *= 2;
	}

	for (int kind_index = 0; kind_index < 4; kind_index++)
	{
		ym_trace_record_t* records = NULL;
		size_t count = 0;
		TEST_ASSERT_TRUE(ym_trace_generate(kinds[kind_index],
		                                   YM_OPTIMIZE_TEST_TRACE_OPERATIONS, 1,
		                                   &records, &count) == 0);

		ym_trace_t trace = {records, count};
		ym_size_histogram_t histogram = {NULL, NULL, 0, 0};
		TEST_ASSERT_TRUE(ym_size_histogram_add_trace(&histogram, &trace) == 0);
		TEST_ASSERT_TRUE(ym_size_histogram_finalize(&histogram) == 0);

		double power_of_two_waste =
		    ym_classes_waste(&histogram, power_of_two_classes,
		                     YM_OPTIMIZE_POWER_OF_TWO_CLASS_COUNT_TEST,
		                     YM_OPTIMIZE_TEST_SLAB_SIZE);

		uint64_t dp_classes[16];
		size_t dp_count = ym_optimize_classes(&histogram, 16, YM_OPTIMIZE_TEST_SLAB_SIZE,
		                                      dp_classes);
		double dp_waste = ym_classes_waste(&histogram, dp_classes, dp_count,
		                                   YM_OPTIMIZE_TEST_SLAB_SIZE);

		/* Act and Assert */
		TEST_ASSERT_TRUE(dp_waste < power_of_two_waste);

		ym_size_histogram_destroy(&histogram);
		free(records);
	}
}

static ym_trace_record_t make_record(uint64_t timestamp, uint64_t pointer, uint64_t size,
                                     uint32_t thread_number, uint8_t operation)
{
	ym_trace_record_t record;
	record.timestamp = timestamp;
	record.pointer = pointer;
	record.argument = 0;
	record.size = size;
	record.thread = thread_number;
	record.operation = operation;
	record.padding[0] = 0;
	record.padding[1] = 0;
	record.padding[2] = 0;
	return record;
}

void test_ClassStatistics_CrossThreadFrees_SuggestsC(void)
{
	/* Arrange: thread 1 mallocs three 100-byte blocks, thread 2 frees two of
	 * them, thread 1 frees the third. */
	ym_trace_record_t records[6];
	records[0] = make_record(0, 0x1000, 100, 1, YM_TRACE_MALLOC);
	records[1] = make_record(1, 0x2000, 100, 1, YM_TRACE_MALLOC);
	records[2] = make_record(2, 0x3000, 100, 1, YM_TRACE_MALLOC);
	records[3] = make_record(3, 0x2000, 0, 2, YM_TRACE_FREE);
	records[4] = make_record(4, 0x3000, 0, 2, YM_TRACE_FREE);
	records[5] = make_record(5, 0x1000, 0, 1, YM_TRACE_FREE);

	ym_trace_t trace = {records, 6};
	ym_trace_sort_by_timestamp(&trace);

	ym_replay_plan_t plan = {NULL, 0, NULL, 0, NULL, 0};
	TEST_ASSERT_TRUE(ym_replay_prepare(&trace, &plan) == 0);
	TEST_ASSERT_TRUE(plan.dropped == 0);

	ym_class_statistics_t statistics[YM_SIZE_CLASS_COUNT];
	TEST_ASSERT_TRUE(ym_class_statistics_compute(&plan, statistics) == 0);

	unsigned class_index = ym_size_class_of(100);

	/* Act and Assert: two of the three frees come from another thread, so
	 * 2 * 2 > 3 gives C. Lifetimes 2, 2 and 5 have median 2. */
	TEST_ASSERT_TRUE(statistics[class_index].requests == 3);
	TEST_ASSERT_TRUE(statistics[class_index].frees == 3);
	TEST_ASSERT_TRUE(statistics[class_index].cross_thread_frees == 2);
	TEST_ASSERT_TRUE(statistics[class_index].median_lifetime == 2);
	TEST_ASSERT_TRUE(ym_class_suggest_strategy(statistics, class_index, 3) == 'C');

	ym_replay_plan_destroy(&plan);
}

void test_ClassStatistics_RequestsOnly_SuggestsA(void)
{
	/* Arrange */
	ym_trace_record_t records[2];
	records[0] = make_record(0, 0x1000, 100, 1, YM_TRACE_MALLOC);
	records[1] = make_record(1, 0x2000, 100, 1, YM_TRACE_MALLOC);

	ym_trace_t trace = {records, 2};
	ym_replay_plan_t plan = {NULL, 0, NULL, 0, NULL, 0};
	TEST_ASSERT_TRUE(ym_replay_prepare(&trace, &plan) == 0);

	ym_class_statistics_t statistics[YM_SIZE_CLASS_COUNT];
	TEST_ASSERT_TRUE(ym_class_statistics_compute(&plan, statistics) == 0);

	unsigned class_index = ym_size_class_of(100);

	/* Act and Assert */
	TEST_ASSERT_TRUE(statistics[class_index].requests == 2);
	TEST_ASSERT_TRUE(statistics[class_index].frees == 0);
	TEST_ASSERT_TRUE(statistics[class_index].median_lifetime == 0);
	TEST_ASSERT_TRUE(ym_class_suggest_strategy(statistics, class_index, 2) == 'A');

	ym_replay_plan_destroy(&plan);
}

void test_ClassStatistics_LargeRareClass_SuggestsB(void)
{
	/* Arrange */
	ym_class_statistics_t statistics[YM_SIZE_CLASS_COUNT];
	memset(statistics, 0, sizeof(statistics));
	unsigned class_index = ym_size_class_of(16384);
	statistics[class_index].requests = 1;
	TEST_ASSERT_TRUE(ym_size_class_size(class_index) > 8192);

	/* Act and Assert: 1 * 200 < 1000 requests in total. */
	TEST_ASSERT_TRUE(ym_class_suggest_strategy(statistics, class_index, 1000) == 'B');
}

void test_ClassStatistics_ProducerConsumer_EveryFreedClassSuggestsC(void)
{
	/* Arrange */
	ym_trace_record_t* records = NULL;
	size_t count = 0;
	TEST_ASSERT_TRUE(ym_trace_generate("producer_consumer",
	                                   YM_OPTIMIZE_TEST_TRACE_OPERATIONS, 1,
	                                   &records, &count) == 0);

	ym_trace_t trace = {records, count};
	ym_trace_sort_by_timestamp(&trace);

	ym_replay_plan_t plan = {NULL, 0, NULL, 0, NULL, 0};
	TEST_ASSERT_TRUE(ym_replay_prepare(&trace, &plan) == 0);

	ym_class_statistics_t statistics[YM_SIZE_CLASS_COUNT];
	TEST_ASSERT_TRUE(ym_class_statistics_compute(&plan, statistics) == 0);

	/* Act and Assert: producers hand every block to another thread, so every
	 * class with frees is above the 50 % cross-thread share. */
	uint64_t total_requests = 0;
	for (size_t class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
		total_requests += statistics[class_index].requests;
	TEST_ASSERT_TRUE(total_requests > 0);

	for (size_t class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		if (statistics[class_index].frees > 0)
			TEST_ASSERT_TRUE(ym_class_suggest_strategy(statistics,
			                                           (unsigned) class_index,
			                                           total_requests) == 'C');
	}

	ym_replay_plan_destroy(&plan);
	free(records);
}

void test_ClassStatistics_Uniform_EveryClassSuggestsA(void)
{
	/* Arrange */
	ym_trace_record_t* records = NULL;
	size_t count = 0;
	TEST_ASSERT_TRUE(ym_trace_generate("uniform", YM_OPTIMIZE_TEST_TRACE_OPERATIONS, 1,
	                                   &records, &count) == 0);

	ym_trace_t trace = {records, count};
	ym_trace_sort_by_timestamp(&trace);

	ym_replay_plan_t plan = {NULL, 0, NULL, 0, NULL, 0};
	TEST_ASSERT_TRUE(ym_replay_prepare(&trace, &plan) == 0);

	ym_class_statistics_t statistics[YM_SIZE_CLASS_COUNT];
	TEST_ASSERT_TRUE(ym_class_statistics_compute(&plan, statistics) == 0);

	/* Act and Assert: threads only free their own blocks and every size is
	 * at most 4096 bytes, so no class reaches C or B. */
	uint64_t total_requests = 0;
	for (size_t class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
		total_requests += statistics[class_index].requests;
	TEST_ASSERT_TRUE(total_requests > 0);

	for (size_t class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		if (statistics[class_index].requests > 0)
			TEST_ASSERT_TRUE(ym_class_suggest_strategy(statistics,
			                                           (unsigned) class_index,
			                                           total_requests) == 'A');
	}

	ym_replay_plan_destroy(&plan);
	free(records);
}

void run_optimize_tests(void)
{
	RUN_TEST(test_SizeHistogramFinalize_MixedSizes_RoundsAndMerges);
	RUN_TEST(test_ClassesWaste_HandComputedCase_MatchesFormula);
	RUN_TEST(test_OptimizeClasses_SmallHistogram_MatchesBruteForce);
	RUN_TEST(test_OptimizeClasses_FewerSizesThanLimit_ReturnsAllSizes);
	RUN_TEST(test_OptimizeClasses_GeneratedTraces_Dp16BeatsPowerOfTwo);
	RUN_TEST(test_ClassStatistics_CrossThreadFrees_SuggestsC);
	RUN_TEST(test_ClassStatistics_RequestsOnly_SuggestsA);
	RUN_TEST(test_ClassStatistics_LargeRareClass_SuggestsB);
	RUN_TEST(test_ClassStatistics_ProducerConsumer_EveryFreedClassSuggestsC);
	RUN_TEST(test_ClassStatistics_Uniform_EveryClassSuggestsA);
}