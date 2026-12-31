#include "replay.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bench_timing.h"

/* Trace replay engine (docs/DESIGN.md 13.2). Tools code, so libc malloc
 * and stdio are fine here. */

#define YM_REPLAY_MAP_EMPTY_KEY 0ULL
#define YM_REPLAY_MAP_TOMBSTONE_KEY UINT64_MAX

/* Open-addressing hash map with tombstones. Keys are trace pointers (never
 * 0) or thread numbers plus one, so 0 marks an empty slot and UINT64_MAX a
 * removed one. The table is sized to the next power of two >= 2 * expected
 * entries, so at most half of the slots are ever live and a probe always
 * terminates at an empty slot. */
typedef struct ym_replay_map_s
{
	uint64_t* keys;   /* empty: YM_REPLAY_MAP_EMPTY_KEY, removed: YM_REPLAY_MAP_TOMBSTONE_KEY */
	int64_t* values;  /* event index or replay thread index; -1 on a tombstone */
	size_t capacity;  /* power of two >= 2 * expected entries */
	size_t shift;     /* 64 - log2(capacity), for Fibonacci hashing */
} ym_replay_map_t;

static size_t ym_replay_map_log2_floor(size_t value)
{
	size_t log = 0;
	while (value > 1)
	{
		value >>= 1;
		log++;
	}
	return log;
}

/* Initialises a map for `expected_entries` entries. Returns 0 on success,
 * -1 on out of memory. */
static int ym_replay_map_init(ym_replay_map_t* map, size_t expected_entries)
{
	if (expected_entries > SIZE_MAX / 2)
		return -1;

	size_t capacity = 2;
	while (capacity < expected_entries * 2)
		capacity *= 2;

	map->keys = calloc(capacity, sizeof(uint64_t));
	map->values = malloc(capacity * sizeof(int64_t));
	if (map->keys == NULL || map->values == NULL)
	{
		free(map->keys);
		free(map->values);
		map->keys = NULL;
		map->values = NULL;
		map->capacity = 0;
		map->shift = 0;
		return -1;
	}

	map->capacity = capacity;
	map->shift = 64 - ym_replay_map_log2_floor(capacity);
	return 0;
}

static void ym_replay_map_destroy(ym_replay_map_t* map)
{
	free(map->keys);
	free(map->values);
	map->keys = NULL;
	map->values = NULL;
	map->capacity = 0;
	map->shift = 0;
}

/* Fibonacci hashing over the high bits; the capacity is a power of two. */
static size_t ym_replay_map_slot(const ym_replay_map_t* map, uint64_t key)
{
	return (size_t) ((key * 0x9E3779B97F4A7C15ULL) >> map->shift);
}

/* Returns 1 and stores the value when the key is present, 0 otherwise. */
static int ym_replay_map_find(const ym_replay_map_t* map, uint64_t key, int64_t* value)
{
	size_t slot = ym_replay_map_slot(map, key);
	for (size_t probe = 0; probe < map->capacity; probe++)
	{
		uint64_t slot_key = map->keys[slot];
		if (slot_key == key)
		{
			*value = map->values[slot];
			return 1;
		}
		if (slot_key == YM_REPLAY_MAP_EMPTY_KEY)
			return 0;
		slot = (slot + 1) & (map->capacity - 1);
	}
	return 0; /* unreachable: the load factor stays at or below one half */
}

/* Inserts or replaces the value for the key, reusing the first tombstone
 * when one was passed. Returns 0 on success, -1 if the table is full
 * (unreachable at the chosen load factor). */
static int ym_replay_map_insert(ym_replay_map_t* map, uint64_t key, int64_t value)
{
	size_t slot = ym_replay_map_slot(map, key);
	size_t first_reusable = SIZE_MAX;

	for (size_t probe = 0; probe < map->capacity; probe++)
	{
		uint64_t slot_key = map->keys[slot];
		if (slot_key == key)
		{
			map->values[slot] = value;
			return 0;
		}
		if (slot_key == YM_REPLAY_MAP_EMPTY_KEY)
		{
			if (first_reusable != SIZE_MAX)
				slot = first_reusable;
			map->keys[slot] = key;
			map->values[slot] = value;
			return 0;
		}
		if (slot_key == YM_REPLAY_MAP_TOMBSTONE_KEY && first_reusable == SIZE_MAX)
			first_reusable = slot;
		slot = (slot + 1) & (map->capacity - 1);
	}
	return -1;
}

/* Removes the key, leaving a tombstone. Returns 0 on success, -1 when the
 * key is not present. */
static int ym_replay_map_remove(ym_replay_map_t* map, uint64_t key)
{
	size_t slot = ym_replay_map_slot(map, key);
	for (size_t probe = 0; probe < map->capacity; probe++)
	{
		uint64_t slot_key = map->keys[slot];
		if (slot_key == key)
		{
			map->keys[slot] = YM_REPLAY_MAP_TOMBSTONE_KEY;
			map->values[slot] = -1;
			return 0;
		}
		if (slot_key == YM_REPLAY_MAP_EMPTY_KEY)
			return -1;
		slot = (slot + 1) & (map->capacity - 1);
	}
	return -1;
}

int ym_replay_prepare(const ym_trace_t* sorted_trace, ym_replay_plan_t* plan)
{
	if (sorted_trace == NULL || plan == NULL)
		return -1;
	if (sorted_trace->count > 0 && sorted_trace->records == NULL)
		return -1;

	plan->records = sorted_trace->records;
	plan->count = sorted_trace->count;
	plan->dependency = NULL;
	plan->thread_of_event = NULL;
	plan->thread_count = 0;
	plan->dropped = 0;

	if (sorted_trace->count == 0)
		return 0;

	plan->dependency = calloc(sorted_trace->count, sizeof(int64_t));
	plan->thread_of_event = calloc(sorted_trace->count, sizeof(uint32_t));
	if (plan->dependency == NULL || plan->thread_of_event == NULL)
	{
		ym_replay_plan_destroy(plan);
		return -1;
	}

	ym_replay_map_t pointer_map;
	ym_replay_map_t thread_map;
	if (ym_replay_map_init(&pointer_map, sorted_trace->count) != 0)
	{
		ym_replay_plan_destroy(plan);
		return -1;
	}
	if (ym_replay_map_init(&thread_map, sorted_trace->count) != 0)
	{
		ym_replay_map_destroy(&pointer_map);
		ym_replay_plan_destroy(plan);
		return -1;
	}

	uint32_t next_thread_index = 0;

	for (size_t event_index = 0; event_index < sorted_trace->count; event_index++)
	{
		const ym_trace_record_t* record = &sorted_trace->records[event_index];
		plan->dependency[event_index] = -1;

		/* Replay thread: distinct trace thread numbers in order of first
		 * appearance. Thread numbers start at 1 in the format, but store
		 * thread + 1 so the map can keep using 0 as the empty key. */
		int64_t thread_index = -1;
		uint64_t thread_key = (uint64_t) record->thread + 1;
		if (!ym_replay_map_find(&thread_map, thread_key, &thread_index))
		{
			thread_index = (int64_t) next_thread_index;
			next_thread_index++;
			ym_replay_map_insert(&thread_map, thread_key, thread_index);
		}
		plan->thread_of_event[event_index] = (uint32_t) thread_index;

		switch (record->operation)
		{
		case YM_TRACE_MALLOC:
		case YM_TRACE_CALLOC:
		case YM_TRACE_ALIGNED:
			if (record->pointer != 0)
				ym_replay_map_insert(&pointer_map, record->pointer, (int64_t) event_index);
			break;
		case YM_TRACE_FREE:
		{
			int64_t producing_index = -1;
			if (ym_replay_map_find(&pointer_map, record->pointer, &producing_index))
			{
				plan->dependency[event_index] = producing_index;
				ym_replay_map_remove(&pointer_map, record->pointer);
			}
			else
				plan->dropped++; /* no live allocation: skipped at replay */
			break;
		}
		case YM_TRACE_REALLOC:
			if (record->argument != 0)
			{
				int64_t producing_index = -1;
				if (ym_replay_map_find(&pointer_map, record->argument, &producing_index))
				{
					plan->dependency[event_index] = producing_index;
					ym_replay_map_remove(&pointer_map, record->argument);
				}
				else
					plan->dropped++; /* behaves like a malloc at replay */
			}
			if (record->pointer != 0)
				ym_replay_map_insert(&pointer_map, record->pointer, (int64_t) event_index);
			break;
		default:
			break; /* unknown operation: ignored */
		}
	}

	ym_replay_map_destroy(&pointer_map);
	ym_replay_map_destroy(&thread_map);

	plan->thread_count = next_thread_index;
	return 0;
}

void ym_replay_plan_destroy(ym_replay_plan_t* plan)
{
	if (plan == NULL)
		return;

	free(plan->dependency);
	free(plan->thread_of_event);
	plan->dependency = NULL;
	plan->thread_of_event = NULL;
	plan->records = NULL;
	plan->count = 0;
	plan->thread_count = 0;
	plan->dropped = 0;
}

/* Shared replay state. results[i] holds the replay pointer of event i, or 1
 * when that allocation failed; 0 means "not produced yet". consumed[i] is
 * set by the thread that consumes a result and is only read after the
 * join, so a plain store is enough. */
typedef struct ym_replay_shared_s
{
	_Atomic(uintptr_t)* results;
	uint8_t* consumed;
	_Atomic uint32_t ready_count;
	_Atomic int start_flag;
	_Atomic int shutdown_flag;
} ym_replay_shared_t;

typedef struct ym_replay_thread_s
{
	const ym_replay_plan_t* plan;
	const ym_bench_allocator_t* allocator;
	ym_replay_shared_t* shared;
	uint32_t thread_index;
} ym_replay_thread_t;

static void* ym_replay_worker(void* argument)
{
	ym_replay_thread_t* thread = (ym_replay_thread_t*) argument;
	const ym_replay_plan_t* plan = thread->plan;
	const ym_bench_allocator_t* allocator = thread->allocator;
	ym_replay_shared_t* shared = thread->shared;

	/* release: pairs with the acquire load of ready_count in ym_replay_run */
	atomic_fetch_add_explicit(&shared->ready_count, 1, memory_order_release);

	/* acquire: pairs with the release store of start_flag in ym_replay_run */
	while (atomic_load_explicit(&shared->start_flag, memory_order_acquire) == 0)
	{
		/* acquire: pairs with the release store of shutdown_flag in ym_replay_run */
		if (atomic_load_explicit(&shared->shutdown_flag, memory_order_acquire) != 0)
			return NULL;
		sched_yield();
	}

	for (size_t event_index = 0; event_index < plan->count; event_index++)
	{
		if (plan->thread_of_event[event_index] != thread->thread_index)
			continue;

		/* acquire: pairs with the release store of shutdown_flag in ym_replay_run */
		if (atomic_load_explicit(&shared->shutdown_flag, memory_order_acquire) != 0)
			break;

		const ym_trace_record_t* record = &plan->records[event_index];
		int64_t dependency = plan->dependency[event_index];
		uintptr_t old_result = 0;

		if ((record->operation == YM_TRACE_FREE || record->operation == YM_TRACE_REALLOC) && dependency >= 0)
		{
			/* acquire: pairs with the release store of the producing thread */
			while (atomic_load_explicit(&shared->results[(size_t) dependency], memory_order_acquire) == 0)
			{
				/* acquire: pairs with the release store of shutdown_flag in ym_replay_run */
				if (atomic_load_explicit(&shared->shutdown_flag, memory_order_acquire) != 0)
					return NULL; /* the producer never ran; stop this thread */
				sched_yield();
			}

			/* acquire: pairs with the release store of the producing thread */
			old_result = atomic_load_explicit(&shared->results[(size_t) dependency], memory_order_acquire);
			shared->consumed[(size_t) dependency] = 1; /* plain store, read after the join */
		}

		uintptr_t result = 0;
		int produced_result = 0;

		switch (record->operation)
		{
		case YM_TRACE_MALLOC:
		case YM_TRACE_ALIGNED:
		{
			size_t size = record->size != 0 ? (size_t) record->size : 1;
			void* pointer = allocator->allocate(size);
			if (pointer != NULL)
				*(char*) pointer = 0;
			result = pointer != NULL ? (uintptr_t) pointer : 1;
			produced_result = 1;
			break;
		}
		case YM_TRACE_CALLOC:
		{
			size_t size = record->size != 0 ? (size_t) record->size : 1;
			void* pointer = allocator->allocate(size);
			if (pointer != NULL)
			{
				memset(pointer, 0, (size_t) record->size);
				*(char*) pointer = 0;
			}
			result = pointer != NULL ? (uintptr_t) pointer : 1;
			produced_result = 1;
			break;
		}
		case YM_TRACE_REALLOC:
		{
			size_t size = record->size != 0 ? (size_t) record->size : 1;
			void* pointer;
			if (dependency >= 0 && old_result != 1)
				pointer = allocator->reallocate((void*) old_result, size);
			else
				pointer = allocator->allocate(size); /* dropped realloc or failed producer */
			if (pointer != NULL)
				*(char*) pointer = 0;
			result = pointer != NULL ? (uintptr_t) pointer : 1;
			produced_result = 1;
			break;
		}
		case YM_TRACE_FREE:
			if (dependency >= 0 && old_result != 1)
				allocator->release((void*) old_result);
			break; /* a free produces no result */
		default:
			break; /* unknown operation: ignored */
		}

		if (produced_result)
		{
			/* release: pairs with the acquire load in the consuming thread */
			atomic_store_explicit(&shared->results[event_index], result, memory_order_release);
		}
	}

	return NULL;
}

uint64_t ym_replay_run(const ym_replay_plan_t* plan, const ym_bench_allocator_t* allocator)
{
	if (plan == NULL || allocator == NULL)
		return 0;
	if (allocator->allocate == NULL || allocator->release == NULL)
		return 0;

	const size_t count = plan->count;
	const uint32_t thread_count = plan->thread_count;

	ym_replay_shared_t* shared = calloc(1, sizeof(*shared));
	if (shared == NULL)
		return 0;

	shared->results = calloc(count != 0 ? count : 1, sizeof(_Atomic(uintptr_t)));
	shared->consumed = calloc(count != 0 ? count : 1, sizeof(uint8_t));
	if (shared->results == NULL || shared->consumed == NULL)
	{
		free(shared->results);
		free(shared->consumed);
		free(shared);
		return 0;
	}

	pthread_t* threads = NULL;
	ym_replay_thread_t* thread_contexts = NULL;
	if (thread_count > 0)
	{
		threads = calloc(thread_count, sizeof(pthread_t));
		thread_contexts = calloc(thread_count, sizeof(ym_replay_thread_t));
		if (threads == NULL || thread_contexts == NULL)
		{
			free(threads);
			free(thread_contexts);
			free(shared->results);
			free(shared->consumed);
			free(shared);
			return 0;
		}
	}

	uint32_t started_thread_count = 0;
	int create_failed = 0;
	for (uint32_t thread_index = 0; thread_index < thread_count; thread_index++)
	{
		thread_contexts[thread_index].plan = plan;
		thread_contexts[thread_index].allocator = allocator;
		thread_contexts[thread_index].shared = shared;
		thread_contexts[thread_index].thread_index = thread_index;

		if (pthread_create(&threads[thread_index], NULL, ym_replay_worker,
		                   &thread_contexts[thread_index]) != 0)
		{
			create_failed = 1;
			break;
		}
		started_thread_count++;
	}

	if (create_failed)
	{
		/* release: pairs with the acquire shutdown check in every worker */
		atomic_store_explicit(&shared->shutdown_flag, 1, memory_order_release);
		/* release: pairs with the acquire start wait in every worker */
		atomic_store_explicit(&shared->start_flag, 1, memory_order_release);
		for (uint32_t thread_index = 0; thread_index < started_thread_count; thread_index++)
			pthread_join(threads[thread_index], NULL);
		free(threads);
		free(thread_contexts);
		free(shared->results);
		free(shared->consumed);
		free(shared);
		return 0;
	}

	/* acquire: pairs with the release increments of ready_count in the workers */
	while (atomic_load_explicit(&shared->ready_count, memory_order_acquire) != thread_count)
		sched_yield();

	uint64_t start_time = ym_bench_now_nanoseconds();

	/* release: pairs with the acquire load of start_flag in every worker */
	atomic_store_explicit(&shared->start_flag, 1, memory_order_release);

	for (uint32_t thread_index = 0; thread_index < thread_count; thread_index++)
		pthread_join(threads[thread_index], NULL);

	uint64_t elapsed_nanoseconds = ym_bench_now_nanoseconds() - start_time;

	/* Release the results of allocations that no later event consumed. The
	 * join above happens-before everything the workers wrote. */
	for (size_t event_index = 0; event_index < count; event_index++)
	{
		if (plan->records[event_index].operation == YM_TRACE_FREE)
			continue;
		if (shared->consumed[event_index] != 0)
			continue;

		/* relaxed: the pthread_join above establishes happens-before */
		uintptr_t result = atomic_load_explicit(&shared->results[event_index], memory_order_relaxed);
		if (result == 0 || result == 1)
			continue;

		allocator->release((void*) result);
	}

	free(threads);
	free(thread_contexts);
	free(shared->results);
	free(shared->consumed);
	free(shared);

	return elapsed_nanoseconds;
}