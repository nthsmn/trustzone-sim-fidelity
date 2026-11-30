#!/usr/bin/env bash
# Boot the OP-TEE qemu_v8 stack (normal world + secure world consoles).
#
# Usage: run-optee.sh [extra make vars...]
#
# Notes:
#   - Must run inside tmux (or under X): OP-TEE's run target spawns the two
#     serial consoles in tmux panes / xterm windows. `make run-optee` handles
#     this by wrapping the call in `tmux new-session`.
#   - For scripted/headless validation use check-optee.sh instead.
#   - `run-only` skips rebuilding; use build-optee.sh first.
#   - Inside the guest, run `xtest` to exercise the TEE.
#   - To boot with the project QEMU instead of OP-TEE's pinned one, pass e.g.:
#       run-only QEMU_BUILD= QEMU_BIN="${QEMU_INSTALL_DIR}/bin/qemu-system-aarch64"
#     (check src/optee/build/qemu_v8.mk for the exact variable names in the
#      synced revision; they have changed across releases)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

build_dir="${OPTEE_DIR}/build"
[[ -d "${build_dir}" ]] || { echo "OP-TEE tree not found — run fetch-sources.sh optee" >&2; exit 1; }

exec make -C "${build_dir}" run-only "$@"
