#include "optimize.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "replay.h"
#include "size_class.h"
#include "trace_file.h"

/* Size histogram and class optimization (docs/DESIGN.md 13.5) and per-class
 * strategy statistics (docs/DESIGN.md 13.6). */

#define YM_OPTIMIZE_INITIAL_CAPACITY 256
#define YM_OPTIMIZE_MAXIMUM_DISTINCT_SIZES 4096

/* Capacity of the arrays of the histogram grown most recently. The tools are
   single threaded and grow one histogram at a time, so this is a cache, not
   state: a mismatch simply means a fresh allocation. Destroy clears it. */
static ym_size_histogram_t* histogram_capacity_owner = NULL;
static size_t histogram_capacity = 0;

static int histogram_append(ym_size_histogram_t* histogram, uint64_t size)
{
	if (histogram != histogram_capacity_owner)
	{
		histogram_capacity_owner = histogram;
		histogram_capacity = 0;
	}

	if (histogram->count == histogram_capacity)
	{
		size_t new_capacity = (histogram_capacity == 0) ? YM_OPTIMIZE_INITIAL_CAPACITY
		                                                : histogram_capacity * 2;
		uint64_t* new_sizes = (uint64_t*) realloc(histogram->sizes, new_capacity * sizeof(*new_sizes));
		if (new_sizes == NULL)
			return -1;
		uint64_t* new_counts = (uint64_t*) realloc(histogram->counts, new_capacity * sizeof(*new_counts));
		if (new_counts == NULL)
			return -1;
		histogram->sizes = new_sizes;
		histogram->counts = new_counts;
		histogram_capacity = new_capacity;
	}

	histogram->sizes[histogram->count] = size;
	histogram->counts[histogram->count] = 1;
	histogram->count++;
	return 0;
}

int ym_size_histogram_add_trace(ym_size_histogram_t* histogram, const ym_trace_t* trace)
{
	if (histogram == NULL || trace == NULL)
		return -1;

	for (size_t record_index = 0; record_index < trace->count; record_index++)
	{
		const ym_trace_record_t* record = &trace->records[record_index];
		if (record->operation != YM_TRACE_MALLOC && record->operation != YM_TRACE_CALLOC &&
		    record->operation != YM_TRACE_ALIGNED && record->operation != YM_TRACE_REALLOC)
			continue;
		if (record->size < 1 || record->size > YM_MEDIUM_SIZE_MAXIMUM)
			continue;
		if (histogram_append(histogram, record->size) != 0)
			return -1;
	}
	return 0;
}

typedef struct ym_histogram_entry_s
{
	uint64_t size;
	uint64_t count;
} ym_histogram_entry_t;

static int compare_entries(const void* left, const void* right)
{
	const ym_histogram_entry_t* left_entry = (const ym_histogram_entry_t*) left;
	const ym_histogram_entry_t* right_entry = (const ym_histogram_entry_t*) right;
	if (left_entry->size < right_entry->size)
		return -1;
	if (left_entry->size > right_entry->size)
		return 1;
	return 0;
}

/* Rounds size up: 8 for sizes up to 8, else a multiple of 16. With a nonzero
   granularity, rounds up to a multiple of it instead. */
static uint64_t round_size_up(uint64_t size, uint64_t granularity)
{
	if (granularity == 0)
	{
		if (size <= 8)
			return 8;
		return ((size + 15) / 16) * 16;
	}
	return ((size + granularity - 1) / granularity) * granularity;
}

/* Merges equal adjacent sizes of the ascending entry list into fresh arrays.
   Returns the number of merged entries through merged_count. */
static uint64_t* merge_entries(const ym_histogram_entry_t* entries, size_t entry_count,
                               uint64_t** merged_sizes, uint64_t** merged_counts)
{
	uint64_t* sizes = (uint64_t*) malloc(entry_count * sizeof(*sizes));
	uint64_t* counts = (uint64_t*) malloc(entry_count * sizeof(*counts));
	if (sizes == NULL || counts == NULL)
	{
		free(sizes);
		free(counts);
		return NULL;
	}

	size_t merged_count = 0;
	for (size_t entry_index = 0; entry_index < entry_count; entry_index++)
	{
		if (merged_count > 0 && sizes[merged_count - 1] == entries[entry_index].size)
		{
			counts[merged_count - 1] += entries[entry_index].count;
			continue;
		}
		sizes[merged_count] = entries[entry_index].size;
		counts[merged_count] = entries[entry_index].count;
		merged_count++;
	}

	*merged_sizes = sizes;
	*merged_counts = counts;
	return (uint64_t*) (size_t) merged_count;
}

int ym_size_histogram_finalize(ym_size_histogram_t* histogram)
{
	if (histogram == NULL)
		return -1;
	if (histogram->count == 0)
	{
		histogram->granularity = 16;
		return 0;
	}
	if (histogram->sizes == NULL || histogram->counts == NULL)
		return -1;

	ym_histogram_entry_t* entries =
	    (ym_histogram_entry_t*) malloc(histogram->count * sizeof(*entries));
	if (entries == NULL)
		return -1;

	for (size_t entry_index = 0; entry_index < histogram->count; entry_index++)
	{
		entries[entry_index].size = round_size_up(histogram->sizes[entry_index], 0);
		entries[entry_index].count = histogram->counts[entry_index];
	}
	qsort(entries, histogram->count, sizeof(*entries), compare_entries);

	uint64_t* merged_sizes = NULL;
	uint64_t* merged_counts = NULL;
	uint64_t* distinct_pointer = merge_entries(entries, histogram->count, &merged_sizes, &merged_counts);
	free(entries);
	if (distinct_pointer == NULL)
		return -1;
	size_t distinct_count = (size_t) (uintptr_t) distinct_pointer;

	uint64_t granularity = 16;
	while (distinct_count > YM_OPTIMIZE_MAXIMUM_DISTINCT_SIZES)
	{
		granularity *= 2;
		for (size_t entry_index = 0; entry_index < distinct_count; entry_index++)
			merged_sizes[entry_index] = round_size_up(merged_sizes[entry_index], granularity);

		/* Re-merge adjacent equal sizes in place. */
		size_t write_index = 0;
		for (size_t read_index = 0; read_index < distinct_count; read_index++)
		{
			if (write_index > 0 && merged_sizes[write_index - 1] == merged_sizes[read_index])
			{
				merged_counts[write_index - 1] += merged_counts[read_index];
				continue;
			}
			merged_sizes[write_index] = merged_sizes[read_index];
			merged_counts[write_index] = merged_counts[read_index];
			write_index++;
		}
		distinct_count = write_index;
	}

	free(histogram->sizes);
	free(histogram->counts);
	histogram->sizes = merged_sizes;
	histogram->counts = merged_counts;
	histogram->count = distinct_count;
	histogram->granularity = granularity;
	return 0;
}

void ym_size_histogram_destroy(ym_size_histogram_t* histogram)
{
	if (histogram == NULL)
		return;
	free(histogram->sizes);
	free(histogram->counts);
	histogram->sizes = NULL;
	histogram->counts = NULL;
	histogram->count = 0;
	histogram->granularity = 0;
	if (histogram == histogram_capacity_owner)
		histogram_capacity_owner = NULL;
}

uint64_t ym_span_bytes(uint64_t class_size, uint64_t slab_size)
{
	if (class_size == 0 || slab_size == 0)
		return 0;

	uint64_t slabs_per_span = (32 * class_size + slab_size - 1) / slab_size;
	if (slabs_per_span < 1)
		slabs_per_span = 1;
	if (slabs_per_span > 32)
		slabs_per_span = 32;
	return slab_size * slabs_per_span;
}

/* Waste of one class serving object_count requests of request_bytes total. */
static double class_waste(uint64_t class_size, uint64_t object_count, uint64_t request_bytes,
                          uint64_t slab_size)
{
	uint64_t span = ym_span_bytes(class_size, slab_size);
	double internal_waste = (double) class_size * (double) object_count - (double) request_bytes;
	double slab_count = ceil((double) class_size * (double) object_count / (double) span);
	double tail = (double) (span % class_size);
	return internal_waste + tail * slab_count;
}

double ym_classes_waste(const ym_size_histogram_t* histogram, const uint64_t* classes,
                        size_t class_count, uint64_t slab_size)
{
	if (histogram == NULL || classes == NULL || class_count == 0 || slab_size == 0)
		return 0.0;

	double waste = 0.0;
	size_t class_index = 0;
	size_t size_index = 0;
	while (size_index < histogram->count)
	{
		while (class_index < class_count && classes[class_index] < histogram->sizes[size_index])
			class_index++;
		if (class_index >= class_count)
			break; /* sizes above the largest class are skipped */

		uint64_t class_size = classes[class_index];
		uint64_t object_count = 0;
		uint64_t request_bytes = 0;
		while (size_index < histogram->count && histogram->sizes[size_index] <= class_size)
		{
			object_count += histogram->counts[size_index];
			request_bytes += histogram->counts[size_index] * histogram->sizes[size_index];
			size_index++;
		}

		waste += class_waste(class_size, object_count, request_bytes, slab_size);
	}
	return waste;
}

/* Waste of the sizes i..j-1 served by the class sizes[j-1]. */
static double interval_cost(const ym_size_histogram_t* histogram, const uint64_t* count_prefix,
                            const uint64_t* bytes_prefix, size_t start_index, size_t end_index,
                            uint64_t slab_size)
{
	uint64_t class_size = histogram->sizes[end_index - 1];
	uint64_t object_count = count_prefix[end_index] - count_prefix[start_index];
	uint64_t request_bytes = bytes_prefix[end_index] - bytes_prefix[start_index];
	return class_waste(class_size, object_count, request_bytes, slab_size);
}

size_t ym_optimize_classes(const ym_size_histogram_t* histogram, size_t class_limit,
                           uint64_t slab_size, uint64_t* classes)
{
	if (histogram == NULL || classes == NULL || class_limit == 0 || slab_size == 0 ||
	    histogram->count == 0)
		return 0;

	size_t size_count = histogram->count;
	if (size_count <= class_limit)
	{
		for (size_t size_index = 0; size_index < size_count; size_index++)
			classes[size_index] = histogram->sizes[size_index];
		return size_count;
	}

	uint64_t* count_prefix = (uint64_t*) malloc((size_count + 1) * sizeof(*count_prefix));
	uint64_t* bytes_prefix = (uint64_t*) malloc((size_count + 1) * sizeof(*bytes_prefix));
	double* best = (double*) malloc((class_limit + 1) * (size_count + 1) * sizeof(*best));
	size_t* parent = (size_t*) malloc((class_limit + 1) * (size_count + 1) * sizeof(*parent));
	if (count_prefix == NULL || bytes_prefix == NULL || best == NULL || parent == NULL)
	{
		free(count_prefix);
		free(bytes_prefix);
		free(best);
		free(parent);
		return 0;
	}

	count_prefix[0] = 0;
	bytes_prefix[0] = 0;
	for (size_t size_index = 0; size_index < size_count; size_index++)
	{
		count_prefix[size_index + 1] = count_prefix[size_index] + histogram->counts[size_index];
		bytes_prefix[size_index + 1] = bytes_prefix[size_index] +
		                               histogram->counts[size_index] * histogram->sizes[size_index];
	}

	for (size_t cell = 0; cell <= (class_limit + 1) * (size_count + 1); cell++)
		best[cell] = INFINITY;
	best[0] = 0.0; /* best[0][0] = 0, everything else in row 0 stays infinity */

	for (size_t class_number = 1; class_number <= class_limit; class_number++)
	{
		for (size_t end_index = 1; end_index <= size_count; end_index++)
		{
			double best_value = INFINITY;
			size_t best_start = 0;
			for (size_t start_index = 0; start_index < end_index; start_index++)
			{
				double previous = best[(class_number - 1) * (size_count + 1) + start_index];
				if (!isfinite(previous))
					continue;
				double candidate = previous +
				                   interval_cost(histogram, count_prefix, bytes_prefix,
				                                 start_index, end_index, slab_size);
				if (candidate < best_value)
				{
					best_value = candidate;
					best_start = start_index;
				}
			}
			best[class_number * (size_count + 1) + end_index] = best_value;
			parent[class_number * (size_count + 1) + end_index] = best_start;
		}
	}

	size_t best_class_count = 0;
	double best_waste = INFINITY;
	for (size_t class_number = 1; class_number <= class_limit; class_number++)
	{
		double value = best[class_number * (size_count + 1) + size_count];
		if (value < best_waste)
		{
			best_waste = value;
			best_class_count = class_number;
		}
	}

	if (best_class_count == 0)
	{
		free(count_prefix);
		free(bytes_prefix);
		free(best);
		free(parent);
		return 0;
	}

	size_t end_index = size_count;
	for (size_t class_number = best_class_count; class_number >= 1; class_number--)
	{
		size_t start_index = parent[class_number * (size_count + 1) + end_index];
		classes[class_number - 1] = histogram->sizes[end_index - 1];
		end_index = start_index;
	}

	free(count_prefix);
	free(bytes_prefix);
	free(best);
	free(parent);
	return best_class_count;
}

/* One consumer event's lifetime in its producing class, for the median. */
typedef struct ym_class_lifetime_s
{
	unsigned class_index;
	uint64_t lifetime;
} ym_class_lifetime_t;

static int compare_lifetimes(const void* left, const void* right)
{
	const ym_class_lifetime_t* left_lifetime = (const ym_class_lifetime_t*) left;
	const ym_class_lifetime_t* right_lifetime = (const ym_class_lifetime_t*) right;
	if (left_lifetime->class_index < right_lifetime->class_index)
		return -1;
	if (left_lifetime->class_index > right_lifetime->class_index)
		return 1;
	if (left_lifetime->lifetime < right_lifetime->lifetime)
		return -1;
	if (left_lifetime->lifetime > right_lifetime->lifetime)
		return 1;
	return 0;
}

int ym_class_statistics_compute(const ym_replay_plan_t* plan, ym_class_statistics_t* statistics)
{
	if (plan == NULL || statistics == NULL)
		return -1;

	for (size_t class_index = 0; class_index < YM_SIZE_CLASS_COUNT; class_index++)
	{
		statistics[class_index].requests = 0;
		statistics[class_index].frees = 0;
		statistics[class_index].cross_thread_frees = 0;
		statistics[class_index].median_lifetime = 0;
	}

	if (plan->count == 0)
		return 0;

	ym_class_lifetime_t* lifetimes =
	    (ym_class_lifetime_t*) malloc(plan->count * sizeof(*lifetimes));
	if (lifetimes == NULL)
		return -1;

	size_t lifetime_count = 0;

	for (size_t event_index = 0; event_index < plan->count; event_index++)
	{
		const ym_trace_record_t* record = &plan->records[event_index];

		if ((record->operation == YM_TRACE_MALLOC || record->operation == YM_TRACE_CALLOC ||
		     record->operation == YM_TRACE_ALIGNED || record->operation == YM_TRACE_REALLOC) &&
		    record->size >= 1 && record->size <= YM_MEDIUM_SIZE_MAXIMUM)
			statistics[ym_size_class_of((size_t) record->size)].requests++;

		if ((record->operation != YM_TRACE_FREE && record->operation != YM_TRACE_REALLOC) ||
		    plan->dependency[event_index] < 0)
			continue;

		int64_t producer_index = plan->dependency[event_index];
		const ym_trace_record_t* producer = &plan->records[(size_t) producer_index];
		if (producer->size < 1 || producer->size > YM_MEDIUM_SIZE_MAXIMUM)
			continue;

		unsigned class_index = ym_size_class_of((size_t) producer->size);
		statistics[class_index].frees++;
		if (record->thread != producer->thread)
			statistics[class_index].cross_thread_frees++;

		lifetimes[lifetime_count].class_index = class_index;
		lifetimes[lifetime_count].lifetime =
		    (uint64_t) (event_index - (size_t) producer_index);
		lifetime_count++;
	}

	qsort(lifetimes, lifetime_count, sizeof(*lifetimes), compare_lifetimes);

	size_t group_start = 0;
	while (group_start < lifetime_count)
	{
		unsigned class_index = lifetimes[group_start].class_index;
		size_t group_end = group_start;
		while (group_end < lifetime_count && lifetimes[group_end].class_index == class_index)
			group_end++;

		size_t group_count = group_end - group_start;
		if (group_count % 2 == 1)
			statistics[class_index].median_lifetime =
			    lifetimes[group_start + group_count / 2].lifetime;
		else
			statistics[class_index].median_lifetime =
			    (lifetimes[group_start + group_count / 2 - 1].lifetime +
			     lifetimes[group_start + group_count / 2].lifetime) / 2;

		group_start = group_end;
	}

	free(lifetimes);
	return 0;
}

char ym_class_suggest_strategy(const ym_class_statistics_t* statistics, unsigned class_index,
                               uint64_t total_requests)
{
	if (statistics == NULL || class_index >= YM_SIZE_CLASS_COUNT)
		return 'A';

	const ym_class_statistics_t* class_statistics = &statistics[class_index];
	if (class_statistics->frees > 0 &&
	    class_statistics->cross_thread_frees * 2 > class_statistics->frees)
		return 'C';
	if (ym_size_class_size(class_index) > YM_SMALL_SIZE_MAXIMUM &&
	    class_statistics->requests * 200 < total_requests)
		return 'B';
	return 'A';
}