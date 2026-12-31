#!/usr/bin/env bash

set -euo pipefail

script_directory="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${script_directory}/.."

mode="${1:-full}"

echo "=== release ==="
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

if [[ "${mode}" != "quick" ]]; then
	echo "=== tsan ==="
	cmake -B build-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DYM_TSAN=ON
	cmake --build build-tsan -j
	ctest --test-dir build-tsan --output-on-failure

	echo "=== ubsan ==="
	cmake -B build-ubsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DYM_UBSAN=ON
	cmake --build build-ubsan -j
	ctest --test-dir build-ubsan --output-on-failure

	echo "=== debug ==="
	cmake -B build-debug -DCMAKE_BUILD_TYPE=Debug -DYM_DEBUG=ON
	cmake --build build-debug -j
	ctest --test-dir build-debug --output-on-failure
fi

echo "check.sh: ALL PASSED"