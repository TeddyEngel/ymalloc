#!/usr/bin/env bash
#
# fetch_external.sh - fetches the mimalloc-bench benchmark sources.
#
# The mimalloc-bench sources are GPL/LGPL licensed and are therefore NOT
# committed to this repository. This script clones them at a pinned commit
# into benchmarks/external/ (git-ignored) so the external benchmark targets
# in CMakeLists.txt can be built.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EXTERNAL_DIR="${SCRIPT_DIR}/external"
TARGET_DIR="${EXTERNAL_DIR}/mimalloc-bench"
REPOSITORY_URL="https://github.com/daanx/mimalloc-bench.git"
PINNED_COMMIT="897d04bb3e384c105e97216b298b0ba0e4a64c9e"

if [ ! -d "${TARGET_DIR}/.git" ]; then
	echo "fetch_external.sh: cloning ${REPOSITORY_URL}"
	mkdir -p "${EXTERNAL_DIR}"
	git clone "${REPOSITORY_URL}" "${TARGET_DIR}"
fi

echo "fetch_external.sh: fetching ${PINNED_COMMIT}"
git -C "${TARGET_DIR}" fetch origin "${PINNED_COMMIT}"
git -C "${TARGET_DIR}" -c advice.detachedHead=false checkout "${PINNED_COMMIT}"

HEAD_COMMIT="$(git -C "${TARGET_DIR}" rev-parse HEAD)"
if [ "${HEAD_COMMIT}" != "${PINNED_COMMIT}" ]; then
	echo "fetch_external.sh: error: HEAD is ${HEAD_COMMIT}, expected ${PINNED_COMMIT}" >&2
	exit 1
fi

echo "fetch_external.sh: mimalloc-bench ready at ${PINNED_COMMIT}"