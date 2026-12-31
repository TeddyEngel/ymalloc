#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/atomic.h"
#include "segment.h"
#include "size_class.h"
#include "slab_pool.h"
#include "ym_common.h"

/* Slab pool stress test (docs/DESIGN.md section 12.5.1): eight threads take
 * and return blocks of two size classes through ym_shared_pool while
 * alternating classes, holding at most STRESS_MAX_HELD blocks per thread.
 * Every held block carries the thread index in its first 8 bytes and is
 * checked before it goes back, so a block returned to the wrong owner or a
 * corrupted chain fails the run. */

#define STRESS_THREAD_COUNT 8
#define STRESS_ITERATIONS 200000
#define STRESS_MAX_HELD 400
#define STRESS_MAX_TAKE 40
#define STRESS_CLASS_SMALL 3   /* 48 bytes */
#define STRESS_CLASS_MEDIUM 40 /* 32 KiB */

typedef struct stress_thread_state_s
{
	uint32_t index;
	uint64_t random_state;
	uint64_t operations;
	ym_block_t* held[STRESS_MAX_HELD];
	uint32_t held_count;
} stress_thread_state_t;

static stress_thread_state_t stress_states[STRESS_THREAD_COUNT];
static _Atomic int stress_error;

static uint64_t stress_next_random(uint64_t* state)
{
	*state ^= *state >> 12;
	*state ^= *state << 25;
	*state ^= *state >> 27;
	return *state * 0x2545F4914F6CDD1DULL;
}

static void* stress_thread_main(void* argument)
{
	stress_thread_state_t* state = (stress_thread_state_t*)argument;
	uint64_t tag = (uint64_t)state->index;

	for (uint32_t iteration = 0; iteration < STRESS_ITERATIONS; iteration++)
	{
		unsigned class_index = (iteration & 1) == 0 ? STRESS_CLASS_SMALL : STRESS_CLASS_MEDIUM;
		int want_return = state->held_count > 0 && (stress_next_random(&state->random_state) & 1) != 0;

		if (want_return)
		{
			uint32_t return_count = 1 + (uint32_t)(stress_next_random(&state->random_state) % state->held_count);
			uint32_t start = (uint32_t)(stress_next_random(&state->random_state) % (state->held_count - return_count + 1));

			ym_block_t* first = state->held[start];
			for (uint32_t offset = 0; offset < return_count; offset++)
			{
				ym_block_t* block = state->held[start + offset];

				uint64_t stored;
				memcpy(&stored, block, sizeof(stored));
				if (stored != tag)
					ym_atomic_store_relaxed(&stress_error, 1);

				block->next = (offset + 1 < return_count) ? state->held[start + offset + 1] : NULL;
			}

			ym_slab_pool_return(&ym_shared_pool, first, return_count);

			uint32_t remaining = state->held_count - start - return_count;
			if (remaining > 0)
				memmove(&state->held[start], &state->held[start + return_count], (size_t)remaining * sizeof(ym_block_t*));
			state->held_count -= return_count;
		}
		else
		{
			uint32_t room = STRESS_MAX_HELD - state->held_count;
			if (room == 0)
				continue;

			uint32_t maximum = 1 + (uint32_t)(stress_next_random(&state->random_state) % STRESS_MAX_TAKE);
			if (maximum > room)
				maximum = room;

			ym_block_t* first = NULL;
			ym_block_t* last = NULL;
			uint32_t count = ym_slab_pool_take(&ym_shared_pool, class_index, maximum, &first, &last);
			if (count == 0)
			{
				ym_atomic_store_relaxed(&stress_error, 1);
				break;
			}

			for (ym_block_t* block = first; block != NULL;)
			{
				ym_block_t* next = block->next;
				memcpy(block, &tag, sizeof(tag));
				state->held[state->held_count++] = block;
				block = next;
			}
		}

		state->operations++;
	}

	return NULL;
}

int main(void)
{
	ym_heap_library_initialize();

	uint32_t iterations = STRESS_ITERATIONS;
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
	iterations = STRESS_ITERATIONS / 10;
#endif
#endif

	pthread_t threads[STRESS_THREAD_COUNT];
	for (uint32_t index = 0; index < STRESS_THREAD_COUNT; index++)
	{
		stress_states[index].index = index;
		stress_states[index].random_state = 0x9E3779B97F4A7C15ULL * (index + 1);
		stress_states[index].operations = 0;
		stress_states[index].held_count = 0;

		if (pthread_create(&threads[index], NULL, stress_thread_main, &stress_states[index]) != 0)
		{
			fprintf(stderr, "stress_slab_pool: pthread_create failed\n");
			return 1;
		}
	}

	for (uint32_t index = 0; index < STRESS_THREAD_COUNT; index++)
		pthread_join(threads[index], NULL);

	if (ym_atomic_load_relaxed(&stress_error) != 0)
	{
		fprintf(stderr, "stress_slab_pool: FAILED\n");
		return 1;
	}

	uint64_t total_operations = 0;
	for (uint32_t index = 0; index < STRESS_THREAD_COUNT; index++)
		total_operations += stress_states[index].operations;

	printf("stress_slab_pool: OK %u threads %u iterations each, %" PRIu64 " operations\n",
		STRESS_THREAD_COUNT, iterations, total_operations);
	return 0;
}