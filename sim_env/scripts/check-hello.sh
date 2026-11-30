#!/usr/bin/env bash
# Boot the OP-TEE qemu_v8 stack headless and run optee_example_hello_world
# inside the TEE (see workloads/hello-tee/hello-check.exp).
#
# Usage: check-hello.sh
#   QEMU_BIN         override the QEMU binary (default: OP-TEE's pinned build;
#                    set to ${QEMU_INSTALL_DIR}/bin/qemu-system-aarch64 to
#                    test the project QEMU build)
#   QEMU_EXTRA_ARGS  appended to the QEMU command line, e.g.
#                    "-plugin /path/libcache.so,l2=on -d plugin -D cache.log"
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

build_dir="${OPTEE_DIR}/build"
bin_dir="${OPTEE_DIR}/out/bin"
QEMU_BIN="${QEMU_BIN:-${OPTEE_DIR}/qemu/build/qemu-system-aarch64}"
[[ -x "${QEMU_BIN}" ]] || {
    echo "QEMU binary not found at ${QEMU_BIN} — build it first" >&2; exit 1; }

# Resolve QEMU_CHECK_ARGS exactly as `make check` would. Use $(info) so make
# prints the raw value; an echo recipe would strip the quotes in -append '...'.
QEMU_CHECK_ARGS="$(make -s -C "${build_dir}" \
    -f Makefile -f <(printf 'print-%%:\n\t$(info $($*))\n\t@:\n') print-QEMU_CHECK_ARGS)"
QEMU_CHECK_ARGS="${QEMU_CHECK_ARGS} ${QEMU_EXTRA_ARGS:-}"
export QEMU="${QEMU_BIN}"
export QEMU_CHECK_ARGS

echo ">> QEMU: ${QEMU}"
echo ">> ARGS: ${QEMU_CHECK_ARGS}"
cd "${bin_dir}"
exec expect "${ASILOMAR_WORKLOADS}/hello-tee/hello-check.exp"
