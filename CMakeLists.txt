cmake_minimum_required(VERSION 3.20)
project(ymalloc LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

enable_testing()

set(SLAB_SOURCES
  src/slab_cache.c
  src/slab.c
)

set(COMMON_COMPILE_OPTIONS
    -Wall
    -Wextra
    -pedantic
)

add_executable(test_all
  tests/test_all.c
  tests/test_slab.c
  tests/test_slab_cache.c
  tests/unity/unity.c
  ${SLAB_SOURCES}
)
target_include_directories(test_all PRIVATE include tests)
target_compile_options(test_all PRIVATE ${COMMON_COMPILE_OPTIONS})
add_test(NAME test_all COMMAND test_all)

add_executable(benchmark
  benchmarks/benchmark.c
  ${SLAB_SOURCES}
)
target_include_directories(benchmark PRIVATE include)
target_compile_options(benchmark PRIVATE ${COMMON_COMPILE_OPTIONS} -O3)
target_link_libraries(benchmark PRIVATE m)