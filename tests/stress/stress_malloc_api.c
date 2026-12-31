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
#define LOCAL_SLOT_COUNT 64
#define QUEUE_CAPACITY 256

/* Iterations per thread; multiplied by the argv[1] scale factor. TSan builds
   divide by 10 below because the instrumented allocator is far slower. */
static long g_operations_per_thread = 100000;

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

static uint64_t next_random(uint64_t* random_state)
{
	uint64_t value = *random_state;
	value ^= value >> 12;
	value ^= value << 25;
	value ^= value >> 27;
	*random_state = value;
	return value * 2685821657736338717ULL;
}

/* 70 % small (1..4096), 25 % medium (4097..262144), 5 % large (262145..2 MiB). */
static size_t pick_size(uint64_t* random_state)
{
	uint64_t percent = next_random(random_state) % 100;
	if (percent < 70)
		return 1 + next_random(random_state) % 4096;
	if (percent < 95)
		return 4097 + next_random(random_state) % (262144 - 4097 + 1);
	return 262145 + next_random(random_state) % (2097152 - 262145 + 1);
}

static void write_tag(void* pointer, size_t size, uint64_t tag)
{
	size_t edge = size < 8 ? size : 8;
	memcpy(pointer, &tag, edge);
	memcpy((uint8_t*)pointer + size - edge, &tag, edge);
}

/* Verifies the head and tail tag regions. For sizes 8..15 the two regions
   overlap, so the tail region is checked first and the head check only covers
   the head-only prefix. */
static int verify_tag(const char* what, uint32_t thread_index, const void* pointer, size_t size, uint64_t tag)
{
	const uint8_t* bytes = (const uint8_t*)pointer;
	size_t edge = size < 8 ? size : 8;

	for (size_t i = 0; i < edge; i++)
	{
		size_t offset = size - edge + i;
		uint8_t expected = (uint8_t)(tag >> (8 * i));
		if (bytes[offset] != expected)
		{
			fprintf(stderr, "stress_malloc_api: tag mismatch (%s) thread %u at byte %zu of %zu (tag %" PRIu64 ", got %02x)\n",
					what, thread_index, offset, size, tag, bytes[offset]);
			return 1;
		}
	}

	size_t head_only = size > edge ? size - edge : 0;
	if (head_only > edge)
		head_only = edge;
	for (size_t i = 0; i < head_only; i++)
	{
		uint8_t expected = (uint8_t)(tag >> (8 * i));
		if (bytes[i] != expected)
		{
			fprintf(stderr, "stress_malloc_api: tag mismatch (%s) thread %u at byte %zu of %zu (tag %" PRIu64 ", got %02x)\n",
					what, thread_index, i, size, tag, bytes[i]);
			return 1;
		}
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

/* Checks that the old tag prefix survived the realloc for the first
   min(old_size, new_size) bytes (capped at the 8-byte tag), then rewrites
   both tags for the new size. For old sizes 8..15 the tail write overlaps
   the head region, so the expected byte at each offset follows the layout
   write_tag left behind: head-only offsets hold tag byte i, overlapped
   offsets hold tag byte i - (old_size - edge). */
static int verify_realloc_prefix(const char* what, uint32_t thread_index,
		const void* pointer, size_t old_size, size_t new_size, uint64_t tag)
{
	size_t checked = old_size < new_size ? old_size : new_size;
	size_t edge = checked < 8 ? checked : 8;
	size_t old_edge = old_size < 8 ? old_size : 8;
	size_t head_only = old_size - old_edge;
	const uint8_t* bytes = (const uint8_t*)pointer;

	for (size_t i = 0; i < edge; i++)
	{
		size_t shift = i < head_only ? i : i - head_only;
		uint8_t expected = (uint8_t)(tag >> (8 * shift));
		if (bytes[i] != expected)
		{
			fprintf(stderr, "stress_malloc_api: realloc prefix mismatch (%s) thread %u at byte %zu of %zu (tag %" PRIu64 ", got %02x)\n",
					what, thread_index, i, checked, tag, bytes[i]);
			return 1;
		}
	}
	return 0;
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
			void* pointer = NULL;

			uint64_t kind = next_random(&state->random_state) % 100;
			if (kind < 40)
			{
				pointer = ym_malloc(size);
			}
			else if (kind < 60)
			{
				pointer = ym_calloc(1, size);
				if (pointer != NULL)
				{
					const uint8_t* bytes = (const uint8_t*)pointer;
					for (size_t j = 0; j < size; j++)
					{
						if (bytes[j] != 0)
						{
							fprintf(stderr, "stress_malloc_api: ym_calloc block not zeroed thread %u at byte %zu\n",
									state->index, j);
							state->error = 1;
							break;
						}
					}
				}
			}
			else if (kind < 80)
			{
				uint32_t exponent = 4 + (uint32_t)(next_random(&state->random_state) % 13);
				size_t alignment = (size_t)1 << exponent;
				int result = ym_posix_memalign(&pointer, alignment, size);
				if (result != 0 || pointer == NULL)
				{
					fprintf(stderr, "stress_malloc_api: ym_posix_memalign(%zu, %zu) failed thread %u (result %d)\n",
							size, alignment, state->index, result);
					state->error = 1;
				}
				else if ((uintptr_t)pointer % alignment != 0)
				{
					fprintf(stderr, "stress_malloc_api: ym_posix_memalign alignment violation thread %u (%p not %zu-aligned)\n",
							state->index, pointer, alignment);
					state->error = 1;
				}
			}
			else
			{
				long slot_index = pick_occupied_slot(state);
				if (slot_index < 0)
				{
					state->operations++;
					continue;
				}
				LiveSlot* slot = &state->live_slots[slot_index];
				size_t new_size = pick_size(&state->random_state);
				void* grown = ym_realloc(slot->pointer, new_size);
				if (grown == NULL)
				{
					fprintf(stderr, "stress_malloc_api: ym_realloc(%zu) returned NULL thread %u\n",
							new_size, state->index);
					state->error = 1;
					state->operations++;
					continue;
				}
				if (verify_realloc_prefix("realloc", state->index, grown, slot->size, new_size, slot->tag) != 0)
					state->error = 1;
				write_tag(grown, new_size, slot->tag);
				slot->pointer = grown;
				slot->size = new_size;
				state->operations++;
				continue;
			}

			if (pointer == NULL)
			{
				fprintf(stderr, "stress_malloc_api: allocation returned NULL thread %u\n", state->index);
				state->error = 1;
				break;
			}
			write_tag(pointer, size, tag);
			state->allocation_count++;

			/* Every fourth allocation is offered to the next thread's inbox; a
			   full queue or a full local array means it stays or goes. */
			int handed_off = 0;
			if (state->allocation_count % 4 == 0)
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
				if (verify_tag("inbox", state->index, pointer, size, tag) != 0)
					state->error = 1;
				/* Cross-thread realloc for half of the inbox objects. */
				if (next_random(&state->random_state) % 2 == 0)
				{
					size_t new_size = pick_size(&state->random_state);
					void* grown = ym_realloc(pointer, new_size);
					if (grown == NULL)
					{
						fprintf(stderr, "stress_malloc_api: cross-thread ym_realloc(%zu) returned NULL thread %u\n",
								new_size, state->index);
						state->error = 1;
					}
					else
					{
						if (verify_realloc_prefix("inbox-realloc", state->index, grown, size, new_size, tag) != 0)
							state->error = 1;
						ym_free(grown);
					}
				}
				else
				{
					ym_free(pointer);
				}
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
			fprintf(stderr, "stress_malloc_api: pthread_mutex_init failed\n");
			return 1;
		}
		for (long j = 0; j < LOCAL_SLOT_COUNT; j++)
			g_thread_states[i].live_slots[j].in_use = 0;
		if (pthread_create(&threads[i], NULL, thread_main, &g_thread_states[i]) != 0)
		{
			fprintf(stderr, "stress_malloc_api: pthread_create failed\n");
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

	printf("stress_malloc_api: OK %ld ops\n", total_operations);
	return 0;
}