cmake_minimum_required(VERSION 3.20)
project(ymalloc LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(YM_TSAN "Build with ThreadSanitizer" OFF)
option(YM_UBSAN "Build with UndefinedBehaviorSanitizer" OFF)
option(YM_DEBUG "Enable allocator debug checks" OFF)
option(YM_TRACE "Enable the allocation trace recorder" OFF)
option(YM_WERROR "Treat warnings as errors" ON)

if(YM_TSAN AND YM_UBSAN)
  message(FATAL_ERROR "YM_TSAN and YM_UBSAN cannot be enabled together")
endif()

set(YM_WARNING_OPTIONS -Wall -Wextra -pedantic)
if(YM_WERROR)
  list(APPEND YM_WARNING_OPTIONS -Werror)
endif()

set(YM_SANITIZER_OPTIONS)
if(YM_TSAN)
  list(APPEND YM_SANITIZER_OPTIONS -fsanitize=thread -fno-omit-frame-pointer -g)
elseif(YM_UBSAN)
  list(APPEND YM_SANITIZER_OPTIONS -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
endif()

add_compile_options(${YM_WARNING_OPTIONS} ${YM_SANITIZER_OPTIONS})
add_link_options(${YM_SANITIZER_OPTIONS})

if(YM_DEBUG)
  add_compile_definitions(YM_DEBUG=1)
endif()
if(YM_TRACE)
  add_compile_definitions(YM_TRACE=1)
endif()

find_package(Threads REQUIRED)

set(YM_SOURCES
  src/cache.c
  src/size_class.c
  src/segment.c
  src/large.c
  src/slab_pool.c
  src/strategy.c
  src/ym_slab.c
  src/heap.c
  src/ymalloc.c
  src/trace.c
  src/platform/os.c
  src/platform/lock.c
  src/platform/thread.c
)

add_library(ymalloc_core STATIC ${YM_SOURCES})
target_include_directories(ymalloc_core PUBLIC include PRIVATE src)
target_link_libraries(ymalloc_core PUBLIC Threads::Threads)

# Same sources with the trace recorder compiled in; the integration test
# links this one and nothing else (docs/DESIGN.md 13.2).
add_library(ymalloc_core_trace STATIC ${YM_SOURCES})
target_include_directories(ymalloc_core_trace PUBLIC include PRIVATE src)
target_compile_definitions(ymalloc_core_trace PRIVATE YM_TRACE=1)
target_link_libraries(ymalloc_core_trace PUBLIC Threads::Threads)

enable_testing()

add_library(ymalloc_bench STATIC
  benchmarks/bench_allocator.c
  benchmarks/bench_limits.c
  benchmarks/bench_random.c
  benchmarks/bench_rows_single.c
  benchmarks/bench_rows_threads.c
  benchmarks/bench_statistics.c
  benchmarks/bench_threads.c
  benchmarks/bench_timing.c
)
target_include_directories(ymalloc_bench PUBLIC benchmarks)
target_link_libraries(ymalloc_bench PUBLIC ymalloc_core)

add_library(ymalloc_tools STATIC tools/trace_file.c tools/trace_generate.c tools/replay.c tools/optimize.c)
target_include_directories(ymalloc_tools PUBLIC tools src)
target_link_libraries(ymalloc_tools PUBLIC ymalloc_bench ymalloc_core)

add_executable(ym_tracegen tools/ym_tracegen.c)
target_link_libraries(ym_tracegen PRIVATE ymalloc_tools)

add_executable(ym_replay tools/ym_replay.c)
target_link_libraries(ym_replay PRIVATE ymalloc_tools)

add_executable(ym_optimize tools/ym_optimize.c)
target_link_libraries(ym_optimize PRIVATE ymalloc_tools)

add_executable(test_all
  tests/unit/test_all.c
  tests/unit/test_cache.c
  tests/unit/test_size_class.c
  tests/unit/test_segment.c
  tests/unit/test_ym_slab.c
  tests/unit/test_heap.c
  tests/unit/test_ymalloc.c
  tests/unit/test_large.c
  tests/unit/test_slab_pool.c
  tests/unit/test_strategy.c
  tests/unit/test_os.c
  tests/unit/test_lock.c
  tests/unit/test_thread.c
  tests/unit/test_trace.c
  tests/unit/test_trace_file.c
  tests/unit/test_trace_generate.c
  tests/unit/test_replay.c
  tests/unit/test_optimize.c
  tests/unit/test_bench_statistics.c
  tests/unit/test_bench_random.c
  tests/unit/test_bench_allocator.c
  tests/unit/test_bench_limits.c
  tests/unit/test_bench_threads.c
  tests/unity/unity.c
)
target_include_directories(test_all PRIVATE tests src)
target_compile_definitions(test_all PRIVATE UNITY_INCLUDE_DOUBLE)
target_link_libraries(test_all PRIVATE ymalloc_core ymalloc_bench ymalloc_tools)
add_test(NAME unit COMMAND test_all)
set_tests_properties(unit PROPERTIES LABELS unit)

function(ym_add_stress_test name)
  add_executable(${name} tests/stress/${name}.c)
  target_include_directories(${name} PRIVATE tests src)
  target_link_libraries(${name} PRIVATE ymalloc_core)
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES LABELS stress TIMEOUT 600)
endfunction()

ym_add_stress_test(stress_cache_threads)
ym_add_stress_test(stress_lock)
ym_add_stress_test(stress_thread_slot)
ym_add_stress_test(stress_thread_slot_not_ready)
ym_add_stress_test(stress_slab_remote)
ym_add_stress_test(stress_malloc_threads)
ym_add_stress_test(stress_malloc_producer_consumer)
ym_add_stress_test(stress_malloc_medium)
ym_add_stress_test(stress_malloc_api)
ym_add_stress_test(stress_malloc_thread_churn)
ym_add_stress_test(stress_thread_slot_initialize_race)
ym_add_stress_test(stress_remote_batching)
ym_add_stress_test(stress_remote_concurrent)
ym_add_stress_test(stress_notify_bounce)
ym_add_stress_test(stress_large_cache)
ym_add_stress_test(stress_slab_pool)
ym_add_stress_test(stress_strategy_b)
ym_add_stress_test(stress_strategy_c)

add_executable(trace_integration tests/stress/trace_integration.c)
target_include_directories(trace_integration PRIVATE tests src)
target_link_libraries(trace_integration PRIVATE ymalloc_core_trace)
add_test(NAME trace_integration COMMAND trace_integration)
set_tests_properties(trace_integration PROPERTIES LABELS stress TIMEOUT 600)

add_executable(ym_bench
  benchmarks/ym_bench.c
)
target_link_libraries(ym_bench PRIVATE ymalloc_core ymalloc_bench)
target_compile_options(ym_bench PRIVATE -O3)

add_executable(tls_bench
  benchmarks/tls_bench.c
)
target_include_directories(tls_bench PRIVATE src)
target_link_libraries(tls_bench PRIVATE ymalloc_core ymalloc_bench)
target_compile_options(tls_bench PRIVATE -O3)