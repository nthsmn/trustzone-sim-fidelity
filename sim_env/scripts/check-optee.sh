#!/usr/bin/env bash
# Headless validation of the OP-TEE qemu_v8 stack.
#
# Runs OP-TEE's expect-driven `make check`: boots QEMU (normal and secure
# world), logs in, runs xtest against OP-TEE OS and fails on any regression.
#
# Usage: check-optee.sh [extra make vars, e.g. CHECK_TESTS=...]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

build_dir="${OPTEE_DIR}/build"
[[ -d "${build_dir}" ]] || { echo "OP-TEE tree not found — run fetch-sources.sh optee" >&2; exit 1; }

exec make -C "${build_dir}" check "$@"
