#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "segment.h"
#include "ym_common.h"
#include "ym_slab.h"

/* Multi-producer, single-consumer stress test for the remote free path and
 * the notify protocol (docs/DESIGN.md sections 6.1, 6.3 and 6.4). One slab
 * of 16-byte objects, eight producer threads push disjoint block ranges in
 * random-sized chains while the main thread acts as the owner: it collects,
 * pops, marks every block in a bitmap (a block seen twice is a failure), and
 * exercises try_watch plus the drain role (ym_slab_clear_notified whenever
 * it observes the NOTIFIED state). Each round re-initialises a fresh
 * slab through ym_segment_return_slab and ym_segment_take_slab. */

#define STRESS_OBJECT_SIZE 16
#define STRESS_BLOCK_COUNT (YM_SLAB_SIZE / STRESS_OBJECT_SIZE)
#define STRESS_PRODUCER_COUNT 8
#define STRESS_BLOCKS_PER_PRODUCER (STRESS_BLOCK_COUNT / STRESS_PRODUCER_COUNT)
#define STRESS_MAX_CHAIN_SIZE 32
#define STRESS_DEFAULT_ROUNDS 200

static char stress_heap_storage;
static struct ym_heap_s* const stress_heap = (struct ym_heap_s*)&stress_heap_storage;

static _Atomic int stress_start_flag;
static _Atomic uint64_t stress_notification_count;

typedef struct stress_producer_s
{
	ym_slab_t* slab;
	void** blocks;
	uint32_t range_start;
	uint32_t range_end;
	uint64_t random_state;
} stress_producer_t;

static uint64_t stress_next_random(uint64_t* state)
{
	*state ^= *state >> 12;
	*state ^= *state << 25;
	*state ^= *state >> 27;
	return *state * 0x2545F4914F6CDD1DULL;
}

/* Pushes the producer's disjoint block range in random-sized chains of 1 to
 * STRESS_MAX_CHAIN_SIZE blocks. A push that returns 1 counts as a completed
 * notification; the state stays the sticky NOTIFIED until the owner's drain
 * role clears it, exactly as the real notify_owner path leaves it for the
 * owner's drain after linking the slab into the notified list. */
static void* stress_producer_main(void* argument)
{
	stress_producer_t* producer = (stress_producer_t*)argument;

	while (ym_atomic_load_acquire(&stress_start_flag) == 0)
		sched_yield();

	uint32_t index = producer->range_start;
	while (index < producer->range_end)
	{
		uint32_t chain_size = 1 + (uint32_t)(stress_next_random(&producer->random_state) % STRESS_MAX_CHAIN_SIZE);
		if (index + chain_size > producer->range_end)
			chain_size = producer->range_end - index;

		ym_block_t* first = (ym_block_t*)producer->blocks[index];
		ym_block_t* last = first;
		for (uint32_t offset = 1; offset < chain_size; offset++)
		{
			ym_block_t* next = (ym_block_t*)producer->blocks[index + offset];
			ym_block_set_next(producer->slab, last, next);
			last = next;
		}
		ym_block_set_next(producer->slab, last, NULL);

		if (ym_slab_remote_push(producer->slab, first, last, chain_size) != 0)
			ym_atomic_fetch_add_acq_rel(&stress_notification_count, 1);

		index += chain_size;
	}

	return NULL;
}

/* Runs one full round on a freshly taken slab. Returns 0 and prints the
 * reason on any invariant violation. */
static int stress_run_round(ym_segment_t* segment, void** blocks, uint32_t round_index, uint64_t* total_notifications)
{
	ym_slab_t* slab = ym_segment_take_slab(segment);
	if (slab == NULL)
	{
		fprintf(stderr, "stress_slab_remote: round %u: no free slab\n", round_index);
		return 0;
	}

	ym_slab_initialize(slab, segment, stress_heap, STRESS_OBJECT_SIZE, 0, 0, YM_STRATEGY_A);

	/* Carve the whole slab and pop every block out, so the producers own
	 * all STRESS_BLOCK_COUNT blocks and the free lists start empty. */
	uint32_t carved_count = 0;
	while (ym_slab_carve(slab, NULL, 0) > 0)
	{
		void* object;
		while ((object = ym_slab_pop(slab)) != NULL)
			blocks[carved_count++] = object;
	}
	if (carved_count != STRESS_BLOCK_COUNT)
	{
		fprintf(stderr, "stress_slab_remote: round %u: carved %u of %zu blocks\n", round_index, carved_count, STRESS_BLOCK_COUNT);
		return 0;
	}

	unsigned char seen[STRESS_BLOCK_COUNT];
	memset(seen, 0, sizeof(seen));

	pthread_t producers[STRESS_PRODUCER_COUNT];
	stress_producer_t arguments[STRESS_PRODUCER_COUNT];
	uint32_t created_count = 0;

	ym_atomic_store_relaxed(&stress_start_flag, 0);
	ym_atomic_store_relaxed(&stress_notification_count, 0);

	for (uint32_t producer_index = 0; producer_index < STRESS_PRODUCER_COUNT; producer_index++)
	{
		arguments[producer_index].slab = slab;
		arguments[producer_index].blocks = blocks;
		arguments[producer_index].range_start = producer_index * STRESS_BLOCKS_PER_PRODUCER;
		arguments[producer_index].range_end = arguments[producer_index].range_start + STRESS_BLOCKS_PER_PRODUCER;
		arguments[producer_index].random_state = 0x9E3779B97F4A7C15ULL
			^ ((uint64_t)round_index * 0xC2B2AE3D27D4EB4FULL)
			^ ((uint64_t)producer_index * 0x2545F4914F6CDD1DULL);

		if (pthread_create(&producers[producer_index], NULL, stress_producer_main, &arguments[producer_index]) != 0)
		{
			fprintf(stderr, "stress_slab_remote: round %u: pthread_create failed\n", round_index);
			break;
		}
		created_count++;
	}

	/* release: producers acquire-load the flag before touching the slab */
	ym_atomic_store_release(&stress_start_flag, 1);

	/* Owner loop: collect remote and local frees, pop everything back, mark
	 * the block. When the remote list is empty, watch the slab and count the
	 * notify cycles the producers complete. */
	uint32_t received_count = 0;
	uint32_t successful_watch_count = 0;
	uint32_t completed_watch_count = 0;
	int round_failed = 0;

	while (received_count < STRESS_BLOCK_COUNT)
	{
		uint32_t popped_count = 0;
		ym_slab_collect(slab);

		/* Drain role: the sticky NOTIFIED state is only ever cleared by the
		 * owner, after it has collected. */
		if (ym_slab_notify_state(slab) == YM_NOTIFY_NOTIFIED)
			ym_slab_clear_notified(slab);

		void* object;
		while ((object = ym_slab_pop(slab)) != NULL)
		{
			size_t slot = (size_t)((char*)object - slab->start) / STRESS_OBJECT_SIZE;
			if (seen[slot] != 0)
			{
				fprintf(stderr, "stress_slab_remote: round %u: block %zu received twice\n", round_index, slot);
				round_failed = 1;
				break;
			}
			seen[slot] = 1;
			received_count++;
			popped_count++;
		}
		if (round_failed)
			break;

		if (received_count >= STRESS_BLOCK_COUNT)
			break;

		if ((ym_atomic_load_relaxed(&slab->remote_free) & ~YM_NOTIFY_MASK) == 0)
		{
			if (ym_slab_try_watch(slab) != 0)
			{
				successful_watch_count++;
				uintptr_t state = ym_slab_notify_state(slab);
				if (state == YM_NOTIFY_NOTIFIED || state == YM_NOTIFY_NONE)
					completed_watch_count++;
			}
		}

		if (popped_count == 0)
			sched_yield();
	}

	for (uint32_t producer_index = 0; producer_index < created_count; producer_index++)
		pthread_join(producers[producer_index], NULL);

	uint64_t round_notifications = ym_atomic_load_acquire(&stress_notification_count);

	if (!round_failed && received_count != STRESS_BLOCK_COUNT)
	{
		fprintf(stderr, "stress_slab_remote: round %u: only %u of %zu blocks received\n", round_index, received_count, STRESS_BLOCK_COUNT);
		round_failed = 1;
	}

	if (!round_failed)
	{
		for (size_t slot = 0; slot < STRESS_BLOCK_COUNT; slot++)
		{
			if (seen[slot] == 0)
			{
				fprintf(stderr, "stress_slab_remote: round %u: block %zu never received\n", round_index, slot);
				round_failed = 1;
				break;
			}
		}
	}

	/* Every block collected was popped again, so used must be back at the
	 * initial 4096: this proves collect_remote subtracted exactly the count
	 * it collected, no more and no less. */
	if (!round_failed && slab->used != STRESS_BLOCK_COUNT)
	{
		fprintf(stderr, "stress_slab_remote: round %u: used is %u after the drain\n", round_index, slab->used);
		round_failed = 1;
	}

	/* Every notification consumed a WATCH state, and only a successful
	 * try_watch creates one, so notifications can never exceed the number
	 * of successful watches. */
	if (!round_failed && round_notifications > successful_watch_count)
	{
		fprintf(stderr, "stress_slab_remote: round %u: %llu notifications exceed %u successful watches\n",
			round_index, (unsigned long long)round_notifications, successful_watch_count);
		round_failed = 1;
	}

	/* A watch observed in NOTIFIED or NONE state definitely saw a pusher, and
	 * every pusher that saw a WATCH produces exactly one notification, so
	 * the completed watches can never exceed the notification count. */
	if (!round_failed && round_notifications < completed_watch_count)
	{
		fprintf(stderr, "stress_slab_remote: round %u: %llu notifications below %u completed watches\n",
			round_index, (unsigned long long)round_notifications, completed_watch_count);
		round_failed = 1;
	}

	/* After the join the state can only be NONE, WATCH or NOTIFIED: a pusher
	 * may have landed after the owner's last drain. A NOTIFIED state must
	 * clear to NONE. */
	if (!round_failed)
	{
		uintptr_t final_state = ym_slab_notify_state(slab);
		if (final_state == YM_NOTIFY_NOTIFIED)
		{
			ym_slab_clear_notified(slab);
			if (ym_slab_notify_state(slab) != YM_NOTIFY_NONE)
			{
				fprintf(stderr, "stress_slab_remote: round %u: state not NONE after clearing NOTIFIED\n", round_index);
				round_failed = 1;
			}
		}
		else if (final_state != YM_NOTIFY_NONE && final_state != YM_NOTIFY_WATCH)
		{
			fprintf(stderr, "stress_slab_remote: round %u: unexpected state %lu after producers joined\n",
				round_index, (unsigned long)final_state);
			round_failed = 1;
		}
	}

	if (!round_failed && (ym_atomic_load_relaxed(&slab->remote_free) & ~YM_NOTIFY_MASK) != 0)
	{
		fprintf(stderr, "stress_slab_remote: round %u: blocks left in remote_free at the end\n", round_index);
		round_failed = 1;
	}

	if (!round_failed)
	{
		/* Hand every received block back to the owner free path so the slab
		 * ends the round fully reclaimed: used must land on exactly 0. */
		for (uint32_t index = 0; index < STRESS_BLOCK_COUNT; index++)
			ym_slab_push_local(slab, blocks[index]);

		if (slab->used != 0)
		{
			fprintf(stderr, "stress_slab_remote: round %u: used is %u at the end\n", round_index, slab->used);
			round_failed = 1;
		}
	}

	if (round_failed)
	{
		ym_segment_return_slab(slab);
		return 0;
	}

	ym_segment_return_slab(slab);
	*total_notifications += round_notifications;
	return 1;
}

int main(int argc, char** argv)
{
	uint32_t rounds = STRESS_DEFAULT_ROUNDS;
	if (argc > 1)
	{
		char* end_pointer = NULL;
		unsigned long long parsed_rounds = strtoull(argv[1], &end_pointer, 10);
		if (end_pointer == argv[1] || *end_pointer != '\0' || parsed_rounds == 0)
		{
			fprintf(stderr, "usage: %s [rounds]\n", argv[0]);
			return 1;
		}
		rounds = (uint32_t)parsed_rounds;
	}

	ym_segment_t* segment = ym_segment_create(stress_heap);
	if (segment == NULL)
	{
		fprintf(stderr, "stress_slab_remote: segment create failed\n");
		return 1;
	}

	void* blocks[STRESS_BLOCK_COUNT];
	uint64_t total_notifications = 0;

	for (uint32_t round = 0; round < rounds; round++)
	{
		if (!stress_run_round(segment, blocks, round, &total_notifications))
		{
			ym_segment_destroy(segment);
			return 1;
		}
	}

	ym_segment_destroy(segment);
	printf("stress_slab_remote: OK %u rounds %" PRIu64 " notifications\n", rounds, total_notifications);
	return 0;
}