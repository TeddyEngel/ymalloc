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

#define DEFAULT_THREAD_COUNT 16
#define MAX_THREAD_COUNT 64
#define SLOT_COUNT 2048

/* Ops per thread; multiplied by argv[1] scale factor. TSan builds divide by 10
   below because the instrumented allocator is far slower. */
static long g_opsPerThread = 2000000;

/* Per-slot live object record. */
typedef struct LiveSlot
{
    void* pointer;
    size_t size;
    uint64_t tag;
} LiveSlot;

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

/* xorshift64* PRNG state held per thread. */
typedef struct ThreadState
{
    uint32_t index;
    uint64_t randomState;
    int error;
} ThreadState;

static uint64_t nextRandom(uint64_t* state)
{
    uint64_t value = *state;
    value ^= value >> 12;
    value ^= value << 25;
    value ^= value >> 27;
    *state = value;
    return value * 2685821657736338717ULL;
}

static size_t pickSize(uint64_t randomValue)
{
    uint64_t bucket = randomValue % 100;
    if (bucket < 70)
        return 1 + (randomValue % 100) % 128;
    if (bucket < 95)
        return 129 + (randomValue % 100) % (1024 - 129 + 1);
    return 1025 + (randomValue % 100) % (8192 - 1025 + 1);
}

static void* threadMain(void* argument)
{
    ThreadState* state = (ThreadState*)argument;
    LiveSlot* slots = calloc(SLOT_COUNT, sizeof(*slots));
    if (slots == NULL)
    {
        state->error = 1;
        return NULL;
    }

    uint64_t sequence = 0;
    for (long op = 0; op < g_opsPerThread; op++)
    {
        uint64_t randomValue = nextRandom(&state->randomState);
        size_t slotIndex = randomValue % SLOT_COUNT;
        LiveSlot* slot = &slots[slotIndex];
        if (slot->pointer == NULL)
        {
            size_t size = pickSize(randomValue / SLOT_COUNT);
            uint64_t tag = makeTag(state->index, sequence++);
            void* pointer = ym_malloc(size);
            if (pointer == NULL)
            {
                fprintf(stderr, "stress_malloc_threads: ym_malloc(%zu) returned NULL\n", size);
                state->error = 1;
                break;
            }
            writePattern(pointer, size, tag);
            slot->pointer = pointer;
            slot->size = size;
            slot->tag = tag;
        }
        else
        {
            if (verifyPattern("free", slot->pointer, slot->size, slot->tag) != 0)
            {
                state->error = 1;
                break;
            }
            ym_free(slot->pointer);
            slot->pointer = NULL;
        }
    }

    if (state->error == 0)
    {
        for (size_t i = 0; i < SLOT_COUNT; i++)
        {
            if (slots[i].pointer != NULL)
            {
                if (verifyPattern("final free", slots[i].pointer, slots[i].size, slots[i].tag) != 0)
                {
                    state->error = 1;
                    break;
                }
                ym_free(slots[i].pointer);
            }
        }
    }

    free(slots);
    return NULL;
}

int main(int argc, char** argv)
{
    uint32_t threadCount = DEFAULT_THREAD_COUNT;
    if (argc > 1)
    {
        char* end = NULL;
        long scale = strtol(argv[1], &end, 10);
        if (end == NULL || *end != '\0' || scale < 1)
        {
            fprintf(stderr, "usage: %s [scale] [threadCount]\n", argv[0]);
            return 1;
        }
        g_opsPerThread = 2000000 * scale;
    }
    if (argc > 2)
    {
        char* end = NULL;
        long count = strtol(argv[2], &end, 10);
        if (end == NULL || *end != '\0' || count < 1 || count > MAX_THREAD_COUNT)
        {
            fprintf(stderr, "usage: %s [scale] [threadCount 1-%d]\n", argv[0], MAX_THREAD_COUNT);
            return 1;
        }
        threadCount = (uint32_t)count;
    }

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
    g_opsPerThread /= 10;
#endif
#endif

    ThreadState* states = calloc(threadCount, sizeof(*states));
    pthread_t* threads = calloc(threadCount, sizeof(*threads));
    if (states == NULL || threads == NULL)
    {
        fprintf(stderr, "stress_malloc_threads: allocation failed\n");
        return 1;
    }
    for (uint32_t i = 0; i < threadCount; i++)
    {
        states[i].index = i;
        states[i].randomState = (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ULL + 0xD1B54A32D192ED03ULL;
        states[i].error = 0;
        if (pthread_create(&threads[i], NULL, threadMain, &states[i]) != 0)
        {
            fprintf(stderr, "stress_malloc_threads: pthread_create failed\n");
            return 1;
        }
    }

    long totalOps = 0;
    for (uint32_t i = 0; i < threadCount; i++)
    {
        pthread_join(threads[i], NULL);
        totalOps += g_opsPerThread;
        if (states[i].error != 0)
            return 1;
    }

    printf("stress_malloc_threads: OK %ld ops\n", totalOps);
    free(states);
    free(threads);
    return 0;
}