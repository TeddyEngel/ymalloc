#include "trace_generate.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Deterministic synthetic trace generator (see tools/trace_generate.h). */

#define YM_TRACE_GENERATE_BASE_POINTER 0x100000000ULL
#define YM_TRACE_GENERATE_POINTER_STRIDE 16ULL

typedef enum ym_trace_kind_e
{
	YM_TRACE_KIND_UNIFORM,
	YM_TRACE_KIND_BIMODAL,
	YM_TRACE_KIND_WEBSERVER,
	YM_TRACE_KIND_PRODUCER_CONSUMER
} ym_trace_kind_t;

typedef struct ym_trace_index_list_s
{
	size_t* indices;
	size_t count;
	size_t capacity;
} ym_trace_index_list_t;

typedef struct ym_trace_thread_s
{
	ym_trace_index_list_t own;
	ym_trace_index_list_t inbox;
	ym_trace_index_list_t request;
	size_t requested_remaining;
} ym_trace_thread_t;

typedef struct ym_trace_generator_s
{
	uint64_t random_state;
	uint64_t clock;

	ym_trace_record_t* records;
	size_t record_count;
	size_t record_capacity;

	uint8_t* live;
	uint32_t* owner;
	size_t allocation_capacity;
	size_t next_allocation_index;

	ym_trace_kind_t kind;
	size_t thread_count;
	ym_trace_thread_t* threads;
} ym_trace_generator_t;

static uint64_t next_random(ym_trace_generator_t* generator)
{
	generator->random_state += 0x9E3779B97F4A7C15ULL;
	uint64_t value = generator->random_state;
	value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ULL;
	value = (value ^ (value >> 27)) * 0x94D049BB133111EBULL;
	return value ^ (value >> 31);
}

static size_t random_range(ym_trace_generator_t* generator, size_t low, size_t high)
{
	return low + (size_t) (next_random(generator) % (uint64_t) (high - low + 1));
}

static int chance(ym_trace_generator_t* generator, uint32_t percent)
{
	return next_random(generator) % 100 < (uint64_t) percent;
}

static void index_list_push(ym_trace_index_list_t* list, size_t index)
{
	if (list->count == list->capacity)
	{
		size_t new_capacity = list->capacity == 0 ? 16 : list->capacity * 2;
		list->indices = realloc(list->indices, new_capacity * sizeof(size_t));
		assert(list->indices != NULL);
		list->capacity = new_capacity;
	}
	list->indices[list->count] = index;
	list->count++;
}

static size_t index_list_pop(ym_trace_index_list_t* list)
{
	assert(list->count > 0);
	list->count--;
	return list->indices[list->count];
}

static size_t index_list_pop_random(ym_trace_generator_t* generator, ym_trace_index_list_t* list)
{
	assert(list->count > 0);
	size_t position = random_range(generator, 0, list->count - 1);
	size_t last_index = list->indices[list->count - 1];
	list->indices[list->count - 1] = list->indices[position];
	list->indices[position] = last_index;
	return index_list_pop(list);
}

static uint64_t allocation_pointer(size_t allocation_index)
{
	return YM_TRACE_GENERATE_BASE_POINTER
	       + YM_TRACE_GENERATE_POINTER_STRIDE * (uint64_t) allocation_index;
}

static void append_record(ym_trace_generator_t* generator, uint64_t pointer, uint64_t size,
                          uint32_t thread_number, uint8_t operation)
{
	if (generator->record_count == generator->record_capacity)
	{
		size_t new_capacity = generator->record_capacity * 2;
		generator->records = realloc(generator->records, new_capacity * sizeof(ym_trace_record_t));
		assert(generator->records != NULL);
		generator->record_capacity = new_capacity;
	}

	generator->clock++;
	ym_trace_record_t* record = &generator->records[generator->record_count];
	record->timestamp = generator->clock;
	record->pointer = pointer;
	record->argument = 0;
	record->size = size;
	record->thread = thread_number;
	record->operation = operation;
	record->padding[0] = 0;
	record->padding[1] = 0;
	record->padding[2] = 0;
	generator->record_count++;
}

static size_t trace_generate_allocate(ym_trace_generator_t* generator, size_t thread_number, size_t size)
{
	size_t allocation_index = generator->next_allocation_index;
	if (allocation_index == generator->allocation_capacity)
	{
		size_t new_capacity = generator->allocation_capacity * 2;
		generator->live = realloc(generator->live, new_capacity);
		generator->owner = realloc(generator->owner, new_capacity * sizeof(uint32_t));
		assert(generator->live != NULL && generator->owner != NULL);
		generator->allocation_capacity = new_capacity;
	}

	generator->live[allocation_index] = 1;
	generator->owner[allocation_index] = (uint32_t) thread_number;
	generator->next_allocation_index++;

	append_record(generator, allocation_pointer(allocation_index), size,
	              (uint32_t) thread_number, YM_TRACE_MALLOC);
	return allocation_index;
}

static void trace_generate_release(ym_trace_generator_t* generator, size_t thread_number, size_t allocation_index)
{
	assert(generator->live[allocation_index]);
	generator->live[allocation_index] = 0;

	append_record(generator, allocation_pointer(allocation_index), 0,
	              (uint32_t) thread_number, YM_TRACE_FREE);
}

static void run_step_uniform_or_bimodal(ym_trace_generator_t* generator, size_t thread_position, int bimodal)
{
	ym_trace_thread_t* thread = &generator->threads[thread_position];
	size_t thread_number = thread_position + 1;

	if (thread->own.count > 0 && (chance(generator, 50) || thread->own.count >= 1000))
	{
		size_t allocation_index = index_list_pop_random(generator, &thread->own);
		trace_generate_release(generator, thread_number, allocation_index);
		return;
	}

	size_t size;
	if (!bimodal)
		size = random_range(generator, 8, 4096);
	else if (chance(generator, 90))
		size = random_range(generator, 16, 64);
	else
		size = random_range(generator, 4096, 65536);

	size_t allocation_index = trace_generate_allocate(generator, thread_number, size);
	index_list_push(&thread->own, allocation_index);
}

static void run_step_webserver(ym_trace_generator_t* generator, size_t thread_position)
{
	ym_trace_thread_t* thread = &generator->threads[thread_position];
	size_t thread_number = thread_position + 1;

	if (thread->inbox.count > 0 && chance(generator, 50))
	{
		size_t allocation_index = index_list_pop_random(generator, &thread->inbox);
		trace_generate_release(generator, thread_number, allocation_index);
		return;
	}

	if (thread->request.count > 0 && thread->requested_remaining == 0)
	{
		size_t allocation_index = index_list_pop(&thread->request);
		trace_generate_release(generator, thread_number, allocation_index);
		return;
	}

	if (thread->requested_remaining == 0)
	{
		thread->requested_remaining = random_range(generator, 20, 60);
		size_t allocation_index = trace_generate_allocate(generator, thread_number,
		                                                  random_range(generator, 4096, 1048576));
		index_list_push(&thread->request, allocation_index);
		return;
	}

	thread->requested_remaining--;
	size_t allocation_index = trace_generate_allocate(generator, thread_number,
	                                                  random_range(generator, 8, 256));
	if (chance(generator, 20))
	{
		size_t target_position = (thread_position + 1
		                          + random_range(generator, 0, generator->thread_count - 2))
		                         % generator->thread_count;
		index_list_push(&generator->threads[target_position].inbox, allocation_index);
		return;
	}
	index_list_push(&thread->request, allocation_index);
}

static void run_step_producer_consumer(ym_trace_generator_t* generator, size_t thread_position)
{
	ym_trace_thread_t* thread = &generator->threads[thread_position];
	size_t thread_number = thread_position + 1;

	if (thread_position < 4)
	{
		size_t allocation_index = trace_generate_allocate(generator, thread_number,
		                                                  random_range(generator, 16, 1024));
		size_t consumer_position = 4 + (allocation_index % 4);
		index_list_push(&generator->threads[consumer_position].inbox, allocation_index);
		return;
	}

	if (thread->inbox.count > 0)
	{
		size_t allocation_index = index_list_pop_random(generator, &thread->inbox);
		trace_generate_release(generator, thread_number, allocation_index);
	}
}

static void run_step(ym_trace_generator_t* generator, size_t thread_position)
{
	switch (generator->kind)
	{
	case YM_TRACE_KIND_UNIFORM:
		run_step_uniform_or_bimodal(generator, thread_position, 0);
		break;
	case YM_TRACE_KIND_BIMODAL:
		run_step_uniform_or_bimodal(generator, thread_position, 1);
		break;
	case YM_TRACE_KIND_WEBSERVER:
		run_step_webserver(generator, thread_position);
		break;
	case YM_TRACE_KIND_PRODUCER_CONSUMER:
		run_step_producer_consumer(generator, thread_position);
		break;
	}
}

static void cleanup_thread(ym_trace_generator_t* generator, size_t thread_position)
{
	ym_trace_thread_t* thread = &generator->threads[thread_position];
	size_t thread_number = thread_position + 1;

	while (thread->request.count > 0)
		trace_generate_release(generator, thread_number, index_list_pop(&thread->request));
	while (thread->own.count > 0)
		trace_generate_release(generator, thread_number, index_list_pop(&thread->own));
	while (thread->inbox.count > 0)
		trace_generate_release(generator, thread_number, index_list_pop(&thread->inbox));
}

int ym_trace_generate(const char* kind, size_t operations, uint64_t seed,
                      ym_trace_record_t** records, size_t* count)
{
	if (kind == NULL)
		return -1;

	ym_trace_kind_t kind_value;
	size_t thread_count;
	if (strcmp(kind, "uniform") == 0)
	{
		kind_value = YM_TRACE_KIND_UNIFORM;
		thread_count = 4;
	}
	else if (strcmp(kind, "bimodal") == 0)
	{
		kind_value = YM_TRACE_KIND_BIMODAL;
		thread_count = 4;
	}
	else if (strcmp(kind, "webserver") == 0)
	{
		kind_value = YM_TRACE_KIND_WEBSERVER;
		thread_count = 8;
	}
	else if (strcmp(kind, "producer_consumer") == 0)
	{
		kind_value = YM_TRACE_KIND_PRODUCER_CONSUMER;
		thread_count = 8;
	}
	else
		return -1;

	if (operations == 0)
		return -1;

	size_t initial_capacity = operations + 16;
	ym_trace_generator_t generator;
	generator.random_state = seed;
	generator.clock = 0;
	generator.records = malloc(initial_capacity * sizeof(ym_trace_record_t));
	generator.record_count = 0;
	generator.record_capacity = initial_capacity;
	generator.live = calloc(initial_capacity, sizeof(uint8_t));
	generator.owner = calloc(initial_capacity, sizeof(uint32_t));
	generator.allocation_capacity = initial_capacity;
	generator.next_allocation_index = 0;
	generator.kind = kind_value;
	generator.thread_count = thread_count;
	generator.threads = calloc(thread_count, sizeof(ym_trace_thread_t));
	assert(generator.records != NULL && generator.live != NULL
	       && generator.owner != NULL && generator.threads != NULL);

	for (size_t step = 0; generator.record_count < operations && step < 4 * operations + 64; step++)
		run_step(&generator, step % thread_count);

	for (size_t thread_position = 0; thread_position < thread_count; thread_position++)
		cleanup_thread(&generator, thread_position);

	*records = generator.records;
	*count = generator.record_count;

	for (size_t thread_position = 0; thread_position < thread_count; thread_position++)
	{
		free(generator.threads[thread_position].own.indices);
		free(generator.threads[thread_position].inbox.indices);
		free(generator.threads[thread_position].request.indices);
	}
	free(generator.threads);
	free(generator.live);
	free(generator.owner);
	return 0;
}