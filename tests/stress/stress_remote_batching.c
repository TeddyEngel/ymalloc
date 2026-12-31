#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include "ymalloc.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OWNER_COUNT 8
#define FREER_COUNT 8
#define OBJECTS_PER_OWNER 20000
#define TOTAL_OBJECTS (OWNER_COUNT * OBJECTS_PER_OWNER)

/* Rounds; multiplied by argv[1] scale factor. TSan builds divide by 10
   below because the instrumented allocator is far slower. */
static long g_rounds = 20;

/* One allocated object with the tag pattern used to detect corruption. */
typedef struct BatchedObject
{
    void* pointer;
    size_t size;
    uint64_t tag;
    int alive;
} BatchedObject;

static uint64_t makeTag(uint32_t threadIndex, uint64_t sequence)
{
    return ((uint64_t)threadIndex << 48) ^ sequence ^ 0x9E3779B97F4A7C15ULL;
}

static void writePattern(void* pointer, size_t size, uint64_t tag)
{
    size_t edge = size < 8 ? size : 8;
    memcpy(pointer, &tag, edge);
    memcpy((uint8_t*)pointer + size - edge, &tag, edge);
    if (size <= 256)
    {
        size_t middleStart = edge;
        size_t middleEnd = size - edge;
        if (middleEnd > middleStart)
            memset((uint8_t*)pointer + middleStart, (int)(uint8_t)tag, middleEnd - middleStart);
    }
}

/* Verifies every byte exactly once with its final expected value. For sizes
   8..15 the head and tail regions overlap, so the tail region is checked
   first and the head check only covers the head-only prefix. */
static int verifyPattern(const char* what, void* pointer, size_t size, uint64_t tag)
{
    const uint8_t* bytes = (const uint8_t*)pointer;
    size_t edge = size < 8 ? size : 8;

    for (size_t i = 0; i < edge; i++)
    {
        size_t offset = size - edge + i;
        uint8_t expected = (uint8_t)(tag >> (8 * i));
        if (bytes[offset] != expected)
        {
            fprintf(stderr, "corruption: %s tail mismatch at byte %zu (size %zu, tag %" PRIu64 ", got %02x)\n",
                    what, offset, size, tag, bytes[offset]);
            return 1;
        }
    }

    size_t headOnly = size > edge ? size - edge : 0;
    if (headOnly > edge)
        headOnly = edge;
    for (size_t i = 0; i < headOnly; i++)
    {
        uint8_t expected = (uint8_t)(tag >> (8 * i));
        if (bytes[i] != expected)
        {
            fprintf(stderr, "corruption: %s head mismatch at byte %zu (size %zu, tag %" PRIu64 ", got %02x)\n",
                    what, i, size, tag, bytes[i]);
            return 1;
        }
    }

    if (size <= 256)
    {
        for (size_t i = edge; i + edge < size; i++)
        {
            if (bytes[i] != (uint8_t)tag)
            {
                fprintf(stderr, "corruption: %s body mismatch at byte %zu (size %zu, tag %" PRIu64 ")\n",
                        what, i, size, tag);
                return 1;
            }
        }
    }
    return 0;
}

static uint64_t nextRandom(uint64_t* state)
{
    uint64_t value = *state;
    value ^= value >> 12;
    value ^= value << 25;
    value ^= value >> 27;
    *state = value;
    return value * 2685821657736338717ULL;
}

static size_t pickBatchedSize(uint64_t randomValue)
{
    return 16 + (size_t)(randomValue % (2048 - 16 + 1));
}

/* Generation-based counting barrier; Apple's pthread.h has no barriers. */
typedef struct CountBarrier
{
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    int parties;
    int waiting;
    int generation;
} CountBarrier;

static void countBarrierInitialize(CountBarrier* barrier, int count)
{
    pthread_mutex_init(&barrier->mutex, NULL);
    pthread_cond_init(&barrier->condition, NULL);
    barrier->parties = count;
    barrier->waiting = count;
    barrier->generation = 0;
}

static void countBarrierWait(CountBarrier* barrier)
{
    pthread_mutex_lock(&barrier->mutex);
    int generation = barrier->generation;
    if (--barrier->waiting == 0)
    {
        barrier->waiting = barrier->parties;
        barrier->generation++;
        pthread_cond_broadcast(&barrier->condition);
    }
    else
    {
        while (barrier->generation == generation)
            pthread_cond_wait(&barrier->condition, &barrier->mutex);
    }
    pthread_mutex_unlock(&barrier->mutex);
}

typedef struct BatchRoundState
{
    uint32_t index;
    BatchedObject* objects;   /* the full shared array */
    uint32_t* permutation;    /* shuffled index order, filled by owner 0 */
    CountBarrier* barrier;
    uint64_t randomState;
    int error;
} BatchRoundState;

/* Per round the protocol is strictly serialized: owners allocate their
 * slice and owner 0 shuffles the free order (barrier A), freers free a
 * permutation slice cross-thread and flush their remote caches (barrier B),
 * owners then allocate a second wave that collects the remote batches and
 * free it locally. Both barriers are hit by every thread even after an
 * error so no thread can hang the others. */
static void* ownerMain(void* argument)
{
    BatchRoundState* state = (BatchRoundState*)argument;

    for (long round = 0; round < g_rounds; round++)
    {
        if (state->error == 0)
        {
            uint64_t sequence = (uint64_t)round * TOTAL_OBJECTS;
            for (long index = 0; index < OBJECTS_PER_OWNER; index++)
            {
                size_t objectIndex = (size_t)state->index * OBJECTS_PER_OWNER + (size_t)index;
                uint64_t randomValue = nextRandom(&state->randomState);
                size_t size = pickBatchedSize(randomValue);
                uint64_t tag = makeTag(state->index, sequence + (uint64_t)index);
                void* pointer = ym_malloc(size);
                if (pointer == NULL)
                {
                    fprintf(stderr, "stress_remote_batching: ym_malloc(%zu) returned NULL\n", size);
                    state->error = 1;
                    break;
                }
                writePattern(pointer, size, tag);
                state->objects[objectIndex].pointer = pointer;
                state->objects[objectIndex].size = size;
                state->objects[objectIndex].tag = tag;
                state->objects[objectIndex].alive = 1;
            }
        }

        /* Owner 0 shuffles only while no freer reads the permutation: the
         * previous round ended at barrier B, and freers read it only after
         * the next barrier A. */
        if (state->index == 0 && state->error == 0)
        {
            for (uint32_t index = TOTAL_OBJECTS - 1; index > 0; index--)
            {
                uint32_t swapIndex = (uint32_t)(nextRandom(&state->randomState) % (index + 1));
                uint32_t temporary = state->permutation[index];
                state->permutation[index] = state->permutation[swapIndex];
                state->permutation[swapIndex] = temporary;
            }
        }

        countBarrierWait(state->barrier);  /* owners allocated; permutation ready */
        countBarrierWait(state->barrier);  /* freers freed their slice and flushed */

        if (state->error == 0)
        {
            /* Second wave: allocate and free again to exercise collection of
             * the remote batches the freers left behind. */
            uint64_t sequence = (uint64_t)round * TOTAL_OBJECTS;
            for (long index = 0; index < OBJECTS_PER_OWNER; index++)
            {
                size_t objectIndex = (size_t)state->index * OBJECTS_PER_OWNER + (size_t)index;
                uint64_t randomValue = nextRandom(&state->randomState);
                size_t size = pickBatchedSize(randomValue);
                uint64_t tag = makeTag(state->index, sequence + (uint64_t)(TOTAL_OBJECTS + index));
                void* pointer = ym_malloc(size);
                if (pointer == NULL)
                {
                    fprintf(stderr, "stress_remote_batching: second-wave ym_malloc(%zu) returned NULL\n", size);
                    state->error = 1;
                    break;
                }
                writePattern(pointer, size, tag);
                state->objects[objectIndex].pointer = pointer;
                state->objects[objectIndex].size = size;
                state->objects[objectIndex].tag = tag;
                state->objects[objectIndex].alive = 1;
            }

            for (long index = 0; index < OBJECTS_PER_OWNER && state->error == 0; index++)
            {
                size_t objectIndex = (size_t)state->index * OBJECTS_PER_OWNER + (size_t)index;
                if (verifyPattern("second-wave free", state->objects[objectIndex].pointer,
                            state->objects[objectIndex].size, state->objects[objectIndex].tag) != 0)
                {
                    state->error = 1;
                    break;
                }
                ym_free(state->objects[objectIndex].pointer);
                state->objects[objectIndex].alive = 0;
            }
        }
    }
    return NULL;
}

static void* freerMain(void* argument)
{
    BatchRoundState* state = (BatchRoundState*)argument;

    for (long round = 0; round < g_rounds; round++)
    {
        countBarrierWait(state->barrier);

        if (state->error == 0)
        {
            uint32_t freerNumber = state->index - OWNER_COUNT;
            size_t sliceStart = (size_t)freerNumber * (TOTAL_OBJECTS / FREER_COUNT);
            size_t sliceEnd = sliceStart + TOTAL_OBJECTS / FREER_COUNT;
            for (size_t position = sliceStart; position < sliceEnd; position++)
            {
                size_t objectIndex = state->permutation[position];
                if (verifyPattern("cross-thread free", state->objects[objectIndex].pointer,
                            state->objects[objectIndex].size, state->objects[objectIndex].tag) != 0)
                {
                    state->error = 1;
                    break;
                }
                ym_free(state->objects[objectIndex].pointer);
                state->objects[objectIndex].alive = 0;
            }
            ym_thread_flush();
        }

        countBarrierWait(state->barrier);
    }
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
        g_rounds = 20 * scale;
    }

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
    g_rounds /= 10;
    if (g_rounds < 1)
        g_rounds = 1;
#endif
#endif

    BatchedObject* objects = calloc((size_t)TOTAL_OBJECTS, sizeof(*objects));
    uint32_t* permutation = malloc((size_t)TOTAL_OBJECTS * sizeof(*permutation));
    if (objects == NULL || permutation == NULL)
    {
        fprintf(stderr, "stress_remote_batching: out of memory\n");
        return 1;
    }
    for (uint32_t index = 0; index < TOTAL_OBJECTS; index++)
        permutation[index] = index;

    CountBarrier barrier;
    countBarrierInitialize(&barrier, OWNER_COUNT + FREER_COUNT);

    BatchRoundState states[OWNER_COUNT + FREER_COUNT];
    pthread_t threads[OWNER_COUNT + FREER_COUNT];
    for (uint32_t index = 0; index < OWNER_COUNT + FREER_COUNT; index++)
    {
        states[index].index = index;
        states[index].objects = objects;
        states[index].permutation = permutation;
        states[index].barrier = &barrier;
        states[index].randomState = (uint64_t)(index + 1) * 0x9E3779B97F4A7C15ULL + 0xD1B54A32D192ED03ULL;
        states[index].error = 0;
        int result;
        if (index < OWNER_COUNT)
            result = pthread_create(&threads[index], NULL, ownerMain, &states[index]);
        else
            result = pthread_create(&threads[index], NULL, freerMain, &states[index]);
        if (result != 0)
        {
            fprintf(stderr, "stress_remote_batching: pthread_create failed\n");
            return 1;
        }
    }

    for (uint32_t index = 0; index < OWNER_COUNT + FREER_COUNT; index++)
    {
        pthread_join(threads[index], NULL);
        if (states[index].error != 0)
            return 1;
    }

    for (uint32_t index = 0; index < TOTAL_OBJECTS; index++)
    {
        if (objects[index].alive)
        {
            fprintf(stderr, "stress_remote_batching: object %u was never freed\n", index);
            return 1;
        }
    }

    free(objects);
    free(permutation);
    printf("stress_remote_batching: OK %ld rounds\n", g_rounds);
    return 0;
}