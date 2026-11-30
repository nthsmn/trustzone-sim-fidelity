#!/usr/bin/env bash
# Build the OP-TEE qemu_v8 TrustZone stack (TF-A + OP-TEE OS + Linux + rootfs).
#
# The OP-TEE build system drives everything from src/optee/build and by
# default builds its own pinned QEMU. To boot with the project QEMU build
# instead, override QEMU_PATH/BINARIES when invoking run (see run-optee.sh).
#
# Usage: build-optee.sh [extra make targets/vars...]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

build_dir="${OPTEE_DIR}/build"
[[ -d "${build_dir}" ]] || { echo "OP-TEE tree not found — run fetch-sources.sh optee" >&2; exit 1; }

echo ">> Fetching OP-TEE reference toolchains (one-time)..."
make -C "${build_dir}" -j2 toolchains

echo ">> Building OP-TEE qemu_v8 stack with -j${NPROC}"
make -C "${build_dir}" -j "${NPROC}" "$@"

echo ">> Done. Boot it with: scripts/run-optee.sh"
