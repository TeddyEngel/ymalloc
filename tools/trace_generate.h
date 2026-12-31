#ifndef YM_TRACE_GENERATE_H
#define YM_TRACE_GENERATE_H

#include <stddef.h>
#include <stdint.h>

#include "trace_format.h"

/* Deterministic synthetic trace generator for the trace tools.
 *
 * Generates a record stream that imitates a multithreaded workload of one
 * of these kinds:
 *   "uniform"           - 4 threads, sizes uniform in [8, 4096]
 *   "bimodal"           - 4 threads, 90 % sizes in [16, 64], 10 % in
 *                         [4096, 65536]
 *   "webserver"         - 8 threads, request buffers plus small blocks,
 *                         20 % of the small blocks handed to another thread
 *   "producer_consumer" - 8 threads, threads 1-4 produce into the inboxes
 *                         of threads 5-8
 *
 * The generator uses splitmix64 seeded with `seed`, so the same
 * (kind, operations, seed) always produces the same trace. Allocation
 * pointers are 0x100000000 + 16 * allocation_index. The caller owns
 * *records and must free() it. Returns 0 on success, -1 for an unknown
 * kind or operations == 0. */
int ym_trace_generate(const char* kind, size_t operations, uint64_t seed,
                      ym_trace_record_t** records, size_t* count);

#endif /* YM_TRACE_GENERATE_H */