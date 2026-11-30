#!/usr/bin/env bash
# Run a command inside the OP-TEE build container.
#
# Usage: scripts/dbuild.sh <workdir relative to this folder's root> <command...>
#        scripts/dbuild.sh 8MMINIILPD4-EVKB/buildroot make foo_defconfig
#
# The folder containing scripts/ is bind-mounted at /work, so the build sees
# the per-board build trees and the br2-external tree.
set -euo pipefail

OPTEE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SUBDIR="${1:?usage: dbuild.sh <workdir> <command...>}"
shift

mkdir -p "$OPTEE_ROOT/.ccache" "$OPTEE_ROOT/.dl"

exec docker run --rm -i \
  -u "$(id -u):$(id -g)" \
  -v "$OPTEE_ROOT:/work" \
  -e HOME=/home/builder \
  -e CCACHE_DIR=/work/.ccache \
  -e BR2_DL_DIR=/work/.dl \
  -w "/work/$SUBDIR" \
  optee-build:22.04 \
  "$@"
