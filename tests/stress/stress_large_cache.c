#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "ymalloc.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define THREAD_COUNT 8
#define LOCAL_SLOT_COUNT 8
#define QUEUE_CAPACITY 64
#define MINIMUM_SIZE 262145
#define MAXIMUM_SIZE (8 * 1024 * 1024)

/* Iterations per thread; multiplied by the argv[1] scale factor. TSan builds
 * divide by 10 below because the instrumented allocator is far slower. */
static long g_operations_per_thread = 20000;

typedef struct LiveSlot
{
	void* pointer;
	size_t size;
	uint64_t tag;
	int in_use;
} LiveSlot;

typedef struct TransferQueue
{
	void* pointers[QUEUE_CAPACITY];
	size_t sizes[QUEUE_CAPACITY];
	uint64_t tags[QUEUE_CAPACITY];
	size_t head;
	size_t count;
	pthread_mutex_t mutex;
} TransferQueue;

typedef struct ThreadState
{
	uint32_t index;
	int error;
	long operations;
	long allocation_count;
	uint64_t random_state;
	LiveSlot live_slots[LOCAL_SLOT_COUNT];
	TransferQueue inbox;
} ThreadState;

static ThreadState g_thread_states[THREAD_COUNT];

static uint64_t make_tag(uint32_t thread_index, uint64_t sequence)
{
	return ((uint64_t)thread_index << 56) | sequence;
}

/* xorshift64; writes the state back so the stream advances. */
static uint64_t next_random(uint64_t* random_state)
{
	uint64_t value = *random_state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	*random_state = value;
	return value;
}

/* Uniform large sizes, above YM_MEDIUM_SIZE_MAXIMUM so every allocation
 * takes the large path. */
static size_t pick_size(uint64_t* random_state)
{
	return MINIMUM_SIZE + next_random(random_state) % (MAXIMUM_SIZE - MINIMUM_SIZE + 1);
}

/* All sizes are at least 262145 bytes, so the first and last 8 bytes never
 * overlap. */
static void write_tag(void* pointer, size_t size, uint64_t tag)
{
	memcpy(pointer, &tag, 8);
	memcpy((uint8_t*)pointer + size - 8, &tag, 8);
}

static int verify_tag(const char* what, uint32_t thread_index, const void* pointer, size_t size, uint64_t tag)
{
	const uint8_t* bytes = (const uint8_t*)pointer;
	uint64_t stored_tag;
	size_t offset;

	memcpy(&stored_tag, bytes, 8);
	if (stored_tag != tag)
	{
		fprintf(stderr, "stress_large_cache: head tag mismatch (%s) thread %u of %zu (tag %" PRIu64 ", got %" PRIu64 ")\n",
				what, thread_index, size, tag, stored_tag);
		return 1;
	}

	offset = size - 8;
	memcpy(&stored_tag, bytes + offset, 8);
	if (stored_tag != tag)
	{
		fprintf(stderr, "stress_large_cache: tail tag mismatch (%s) thread %u at byte %zu of %zu (tag %" PRIu64 ", got %" PRIu64 ")\n",
				what, thread_index, offset, size, tag, stored_tag);
		return 1;
	}
	return 0;
}

/* Returns 0 when the queue is full; the caller then keeps the object locally. */
static int queue_try_push(TransferQueue* queue, void* pointer, size_t size, uint64_t tag)
{
	pthread_mutex_lock(&queue->mutex);
	if (queue->count == QUEUE_CAPACITY)
	{
		pthread_mutex_unlock(&queue->mutex);
		return 0;
	}
	size_t tail = (queue->head + queue->count) % QUEUE_CAPACITY;
	queue->pointers[tail] = pointer;
	queue->sizes[tail] = size;
	queue->tags[tail] = tag;
	queue->count++;
	pthread_mutex_unlock(&queue->mutex);
	return 1;
}

/* Returns 0 when the queue is empty; the caller then frees a local object. */
static int queue_try_pop(TransferQueue* queue, void** pointer, size_t* size, uint64_t* tag)
{
	pthread_mutex_lock(&queue->mutex);
	if (queue->count == 0)
	{
		pthread_mutex_unlock(&queue->mutex);
		return 0;
	}
	*pointer = queue->pointers[queue->head];
	*size = queue->sizes[queue->head];
	*tag = queue->tags[queue->head];
	queue->head = (queue->head + 1) % QUEUE_CAPACITY;
	queue->count--;
	pthread_mutex_unlock(&queue->mutex);
	return 1;
}

static int store_local(ThreadState* state, void* pointer, size_t size, uint64_t tag)
{
	for (long i = 0; i < LOCAL_SLOT_COUNT; i++)
	{
		if (state->live_slots[i].in_use)
			continue;
		state->live_slots[i].pointer = pointer;
		state->live_slots[i].size = size;
		state->live_slots[i].tag = tag;
		state->live_slots[i].in_use = 1;
		return 1;
	}
	return 0;
}

static long pick_occupied_slot(ThreadState* state)
{
	long occupied[LOCAL_SLOT_COUNT];
	long count = 0;
	for (long i = 0; i < LOCAL_SLOT_COUNT; i++)
	{
		if (state->live_slots[i].in_use)
			occupied[count++] = i;
	}
	if (count == 0)
		return -1;
	return occupied[next_random(&state->random_state) % (uint64_t)count];
}

static void free_slot(ThreadState* state, long slot_index)
{
	LiveSlot* slot = &state->live_slots[slot_index];
	if (verify_tag("local", state->index, slot->pointer, slot->size, slot->tag) != 0)
		state->error = 1;
	ym_free(slot->pointer);
	slot->pointer = NULL;
	slot->size = 0;
	slot->tag = 0;
	slot->in_use = 0;
}

static void drain(ThreadState* state)
{
	void* pointer;
	size_t size;
	uint64_t tag;

	while (queue_try_pop(&state->inbox, &pointer, &size, &tag))
	{
		if (verify_tag("inbox", state->index, pointer, size, tag) != 0)
			state->error = 1;
		ym_free(pointer);
	}

	for (long i = 0; i < LOCAL_SLOT_COUNT; i++)
	{
		if (state->live_slots[i].in_use)
			free_slot(state, i);
	}
}

static void* thread_main(void* argument)
{
	ThreadState* state = (ThreadState*)argument;
	uint64_t sequence = 0;

	for (long i = 0; i < g_operations_per_thread; i++)
	{
		uint64_t decision = next_random(&state->random_state);

		if ((decision & 1) == 0)
		{
			size_t size = pick_size(&state->random_state);
			uint64_t tag = make_tag(state->index, sequence);
			sequence++;
			void* pointer = ym_malloc(size);
			if (pointer == NULL)
			{
				fprintf(stderr, "stress_large_cache: ym_malloc(%zu) returned NULL\n", size);
				state->error = 1;
				break;
			}
			write_tag(pointer, size, tag);
			state->allocation_count++;

			/* Every third allocation is offered to the next thread's inbox; a
			   full queue or a full local array means it stays or goes. */
			int handed_off = 0;
			if (state->allocation_count % 3 == 0)
				handed_off = queue_try_push(&g_thread_states[(state->index + 1) % THREAD_COUNT].inbox,
						pointer, size, tag);
			if (!handed_off && !store_local(state, pointer, size, tag))
				ym_free(pointer);
		}
		else
		{
			void* pointer;
			size_t size;
			uint64_t tag;
			if (queue_try_pop(&state->inbox, &pointer, &size, &tag))
			{
				/* Cross-thread free: this object was allocated by another thread. */
				if (verify_tag("inbox", state->index, pointer, size, tag) != 0)
					state->error = 1;
				ym_free(pointer);
			}
			else
			{
				long slot_index = pick_occupied_slot(state);
				if (slot_index >= 0)
					free_slot(state, slot_index);
			}
		}
		state->operations++;
	}

	drain(state);
	ym_thread_flush();
	return NULL;
}

int main(int argc, char** argv)
{
	if (argc > 1)
	{
		char* end = NULL;
		long scale = strtol(argv[1], &end, 10);
		if (end == NULL || *end != '\0' || scale < 1)
		{
			fprintf(stderr, "usage: %s [scale]\n", argv[0]);
			return 1;
		}
		g_operations_per_thread *= scale;
	}

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
	g_operations_per_thread /= 10;
#endif
#endif

	pthread_t threads[THREAD_COUNT];
	for (uint32_t i = 0; i < THREAD_COUNT; i++)
	{
		g_thread_states[i].index = i;
		g_thread_states[i].error = 0;
		g_thread_states[i].operations = 0;
		g_thread_states[i].allocation_count = 0;
		g_thread_states[i].random_state =
				(uint64_t)(i + 1) * 0x9E3779B97F4A7C15ULL + 0xD1B54A32D192ED03ULL;
		g_thread_states[i].inbox.head = 0;
		g_thread_states[i].inbox.count = 0;
		if (pthread_mutex_init(&g_thread_states[i].inbox.mutex, NULL) != 0)
		{
			fprintf(stderr, "stress_large_cache: pthread_mutex_init failed\n");
			return 1;
		}
		for (long j = 0; j < LOCAL_SLOT_COUNT; j++)
			g_thread_states[i].live_slots[j].in_use = 0;
		if (pthread_create(&threads[i], NULL, thread_main, &g_thread_states[i]) != 0)
		{
			fprintf(stderr, "stress_large_cache: pthread_create failed\n");
			return 1;
		}
	}

	for (uint32_t i = 0; i < THREAD_COUNT; i++)
		pthread_join(threads[i], NULL);

	long total_operations = 0;
	for (uint32_t i = 0; i < THREAD_COUNT; i++)
	{
		/* Safety net: anything a thread could not drain before exiting. */
		drain(&g_thread_states[i]);
		if (g_thread_states[i].error != 0)
			return 1;
		total_operations += g_thread_states[i].operations;
	}

	printf("stress_large_cache: OK %ld ops\n", total_operations);
	return 0;
}