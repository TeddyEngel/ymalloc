# ymalloc coding guidelines

These rules apply to every change, whether written by a person or an agent. They come from the SlabAllocator project and the owner's global guidelines. When this file and existing code disagree, this file wins and the code gets fixed in its own commit.

## Project

- C11 (`-std=c11`, no GNU extensions unless wrapped in a platform header), CMake 3.20+.
- Targets: macOS arm64 first, Linux (glibc, arm64 and x86-64) second.
- Build: `./build.sh`. Tests: `./run_tests.sh`. Sanitizer builds: `cmake -B build-tsan -DYM_TSAN=ON` and `cmake -B build-ubsan -DYM_UBSAN=ON`.
- Read `PLAN.md` before starting work. It holds the architecture and the current session.

## Layout

```
include/ymalloc.h          public API only
src/<module>.c             one module per file
src/<module>.h             private header for that module
src/platform/              everything OS specific (mmap, madvise, locks, TLS, zone, interpose)
tests/unit/test_<module>.c one test file per module
tests/stress/              multi-threaded stress tests
tests/unity/               vendored Unity, do not edit
benchmarks/                benchmark harness and scripts
tools/                     trace replayer, size-class optimizer
```

## Naming

- `snake_case` for functions, variables and files. `UPPER_SNAKE_CASE` for macros and constants.
- Public symbols start with `ym_`. Internal symbols shared between files start with `ym_` too and are declared in a private header. File-local functions are `static` and have no prefix.
- Structs: `typedef struct ym_thing_s { ... } ym_thing_t;`, as in the slab code.
- Use full words. No abbreviations in names: `index` not `idx`, `previous_index` not `prev_idx`, `address` not `addr`, `memory` not `mem`, `object_count` not `obj_cnt`. Exceptions: established C and OS names (`size_t`, `mmap`, `errno`) and loop counters `i`, `j`.
- Header guards: `#ifndef YM_<FILE_NAME>_H` / `#define YM_<FILE_NAME>_H` / `#endif`. Never `#pragma once`.

## Formatting

- Tabs for indentation. Allman braces (opening brace on its own line) for functions, structs and multi-line blocks.
- No braces around single-line `if`, `else`, `for` or `while` bodies.
- Pointer star sticks to the type: `char* name`.
- Use early returns (guard clauses) instead of nesting:

  ```c
  void* ym_cache_alloc(ym_cache_t* cache)
  {
  	if (cache == NULL)
  		return NULL;

  	/* main logic here, not indented */
  }
  ```

- Include order in a `.c` file: its own header first, a blank line, system headers in alphabetical order, a blank line, other project headers in alphabetical order.

## Allocator rules

- Never call anything that can allocate from inside the allocator: no `printf`, `malloc`, `strdup`, `qsort`, `dlsym` on hot paths, `pthread_key_create` before bootstrap. Error output goes through `write(2)` with a fixed buffer.
- All OS calls go through `src/platform/`. Core code never calls `mmap`, `madvise` or lock primitives directly.
- Never hardcode the page size. Apple Silicon uses 16 KiB pages. Get it from the platform layer.
- Fast paths (`ym_malloc`, `ym_free`, `ym_cache_alloc`, `ym_cache_free` hits) take no locks, use no atomics and make no function calls that are not inlined. Mark them with `YM_HOT` and slow paths with `YM_COLD` / `YM_NOINLINE`. Use `YM_LIKELY` / `YM_UNLIKELY` only when a benchmark shows it helps.
- Keep hot per-thread data and shared data on separate cache lines (`YM_CACHE_LINE` is 128 bytes on Apple Silicon, 64 on most x86-64).
- Use `assert` for internal invariants. Asserts compile out in release builds, so never put side effects inside them.

## Concurrency rules

- Use C11 `<stdatomic.h>` only, through the wrappers in `src/platform/atomic.h`.
- Every atomic operation states its memory order explicitly. Anything weaker than `memory_order_seq_cst` gets a one-line comment naming the operation it pairs with, for example `/* release: pairs with the acquire exchange in collect_remote_frees() */`.
- Document which thread may touch each field of a shared struct (owner thread only, any thread under a named lock, any thread atomically) in a comment on the field.
- Every lock-free algorithm has a comment explaining why ABA cannot happen, or how it is prevented.
- Any change to concurrent code must pass the TSan build of the unit and stress tests before review.

## Testing

- TDD: write the failing test, make it pass, then clean up. No production code without a test that fails first.
- Unity test functions are named `test_<Function>_<Condition>_<ExpectedResult>`, for example `test_CacheAlloc_WhenSlabFull_GrowsCache`.
- Arrange, Act, Assert, with those three comments in each test.
- One test file per module (`tests/unit/test_size_class.c` for `src/size_class.c`).
- Tests must not depend on the page size or on `sizeof` of internal structs unless that is what they test.
- Broken tests get fixed before any other work, even if they broke in an earlier session.
- Never delete or weaken a test to make it pass.

## Definition of done

A task, milestone or session is done only when all of these hold:

- Every new or changed function has unit tests, written first (TDD), and they pass.
- Every component that can be reached from more than one thread has a stress test under `tests/stress/`, and the stress tests pass in both the release and the TSan builds.
- `./scripts/check.sh` passes: release build, unit tests, stress tests, TSan build, UBSan build, all warning-free.
- Benchmarks show no regression above 5 % against the committed baseline (for performance-relevant changes).
- The work is committed in small commits, one per task, on the milestone branch.

## Performance changes

- Any change to a fast path, size classes, slab refill or the remote-free path comes with a benchmark run (`./benchmarks/run_benchmark.sh`) compared against the committed baseline.
- A regression of more than 5 % on any benchmark row blocks the change unless the owner accepts it.
- Report medians of at least 10 runs, with p95, and the machine they ran on.

## Dependencies

- No new dependencies without approval. Vendored code (Unity, benchmark suites) is pinned to an exact version or commit, never `latest`, `main` or `master`.

## Git

- One branch per milestone, named after the session and part of the plan, for example `s1/segments` or `s2/large-path`. The branch is merged into `main` with `--no-ff` only when its definition of done is met.
- One commit per task. Short imperative subject line (`Add remote-free batch flush`), optional body explaining why.
- Commit with the owner's git identity. Do not change `git config`, do not add co-authored-by trailers or any AI attribution.
- Never push or open a pull request unless asked.

## Working as the implementation agent

- Do exactly the task you were given. Do not touch files outside its scope, rename things you were not asked to rename, or "improve" nearby code.
- Before reporting back, run the build, the unit tests and, for concurrent code, the TSan build. Paste the command and the final lines of output.
- If the task is unclear or the test you were told to write cannot fail, stop and say so instead of guessing.
- Never suppress warnings or sanitizer reports to get a clean run. The build uses `-Wall -Wextra -pedantic` and must stay warning-free.
