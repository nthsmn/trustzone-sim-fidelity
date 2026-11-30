#!/usr/bin/env bash
# Build QEMU (out-of-tree) and install it under build/qemu/install.
#
# Usage: build-qemu.sh [extra configure flags...]
#   QEMU_TARGETS (default aarch64-softmmu,arm-softmmu)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

[[ -d "${QEMU_DIR}" ]] || { echo "QEMU sources not found — run fetch-sources.sh qemu" >&2; exit 1; }

build_dir="${ASILOMAR_BUILD}/qemu/build"
mkdir -p "${build_dir}"
cd "${build_dir}"

echo ">> Configuring QEMU (${QEMU_TARGETS}) -> ${QEMU_INSTALL_DIR}"
"${QEMU_DIR}/configure" \
    --prefix="${QEMU_INSTALL_DIR}" \
    --target-list="${QEMU_TARGETS}" \
    --enable-slirp \
    --enable-fdt \
    --disable-docs \
    "$@"

make -j "${NPROC}"
make install

echo ">> QEMU installed: ${QEMU_INSTALL_DIR}/bin/qemu-system-aarch64"
"${QEMU_INSTALL_DIR}/bin/qemu-system-aarch64" --version
