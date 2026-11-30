#!/usr/bin/env bash
# Add the workload binaries and trusted applications to the QEMU guest rootfs.
#
# Runs inside the dev container. The benchmark harness drives the guest over
# the console only, so everything a workload executes must already be in the
# rootfs: /usr/bin/covert_recv, the TAs under /lib/optee_armtz and, when
# built, pmustat, covert_setrecv, flushreload, evictreload, cachecurve,
# spectrev1, shmline and teetiming.
#
# The files are appended to the decompressed base cpio, which is then
# recompressed and wrapped for U-Boot. The gem5 rootfs has a fixed size and is
# built by build-gem5-checkpoint-fw.sh.
#
# Usage:
#   covert-rootfs.sh qemu          build build/covert/rootfs-qemu.cpio.gz and
#                                  install it as src/optee/out/bin/rootfs.cpio.uboot
#   covert-rootfs.sh restore-qemu  restore the original rootfs.cpio.uboot
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

OUT="${ASILOMAR_BUILD}/covert"
BASE_GZ="${OPTEE_DIR}/out-br/images/rootfs.cpio.gz"
QEMU_LINK="${OPTEE_DIR}/out/bin/rootfs.cpio.gz"
PRISTINE_TARGET="../../out-br/images/rootfs.cpio.gz"   # relative to out/bin
# U-Boot's bootcmd loads rootfs.cpio.uboot (a mkimage-wrapped rootfs.cpio.gz)
# over semihosting, so that is the file to regenerate. Load and entry address
# come from qemu_v8.mk (ROOTFS_*=0x45000000).
UGZ="${OPTEE_DIR}/out/bin/rootfs.cpio.uboot"
UGZ_ORIG="${OUT}/rootfs.cpio.uboot.orig"
MKIMAGE="${OPTEE_DIR}/u-boot/tools/mkimage"

# Append the workload files to the decompressed base cpio at $1, in place.
append_files() {
    local archive="$1" ta stage
    ta="$(ls "${OUT}"/*.ta 2>/dev/null | head -1 || true)"
    [[ -f "${OUT}/covert_recv" && -n "${ta}" ]] || {
        echo "!! missing artifacts in ${OUT} — run workloads/covert-channel/build.sh first" >&2
        exit 1
    }
    stage="$(mktemp -d)"
    mkdir -p "${stage}/usr/bin" "${stage}/lib/optee_armtz"
    install -m 0755 "${OUT}/covert_recv" "${stage}/usr/bin/covert_recv"
    # Install every TA: `ta` above is only an existence check.
    for _ta in "${OUT}"/*.ta; do
        [[ -f "${_ta}" ]] || continue
        install -m 0444 "${_ta}" "${stage}/lib/optee_armtz/$(basename "${_ta}")"
    done
    # Optional binaries are included when built. pmustat is the PMU meter
    # used by the xtest workloads.
    local extra=""
    if [[ -x "${OUT}/pmustat" ]]; then
        install -m 0755 "${OUT}/pmustat" "${stage}/usr/bin/pmustat"
        extra=" + pmustat"
    fi
    # covert_setrecv: per-set occupancy receiver (covert-set).
    if [[ -x "${OUT}/covert_setrecv" ]]; then
        install -m 0755 "${OUT}/covert_setrecv" "${stage}/usr/bin/covert_setrecv"
        extra="${extra} + covert_setrecv"
    fi
    # flushreload: Flush+Reload probe (flush-reload).
    if [[ -x "${OUT}/flushreload" ]]; then
        install -m 0755 "${OUT}/flushreload" "${stage}/usr/bin/flushreload"
        extra="${extra} + flushreload"
    fi
    # Probes for evict-reload, cache-curve, spectre-v1, covert-shmline and
    # tee-timing. The last two also need their TA, installed above.
    for p in evictreload cachecurve spectrev1 shmline teetiming; do
        if [[ -x "${OUT}/${p}" ]]; then
            install -m 0755 "${OUT}/${p}" "${stage}/usr/bin/${p}"
            extra="${extra} + ${p}"
        fi
    done
    # cpio -A appends to the existing archive and rewrites its trailer, so the
    # result is a single valid cpio.
    ( cd "${stage}" && find . -mindepth 1 | sort |
        cpio -o -H newc -A -F "${archive}" --owner=0:0 --quiet )
    rm -rf "${stage}"
    _tas="$(cd "${OUT}" && ls *.ta 2>/dev/null | tr '\n' ' ')"
    echo "   appended covert_recv + TAs[ ${_tas}] ${extra}"
}

case "${1:-}" in
qemu)
    [[ -f "${BASE_GZ}" ]] || { echo "!! base rootfs missing: ${BASE_GZ}" >&2; exit 1; }
    [[ -x "${MKIMAGE}" ]] || { echo "!! mkimage missing: ${MKIMAGE} (build u-boot)" >&2; exit 1; }
    echo ">> Decompressing base -> ${OUT}/rootfs-qemu.cpio"
    gunzip -c "${BASE_GZ}" > "${OUT}/rootfs-qemu.cpio"
    echo ">> Appending channel files"
    append_files "${OUT}/rootfs-qemu.cpio"
    echo ">> Recompressing -> ${OUT}/rootfs-qemu.cpio.gz"
    gzip -9 -f "${OUT}/rootfs-qemu.cpio"
    # Back up the original U-Boot-wrapped rootfs once, then wrap the new one.
    [[ -f "${UGZ_ORIG}" ]] || cp "${UGZ}" "${UGZ_ORIG}"
    echo ">> Wrapping with mkimage -> ${UGZ}"
    "${MKIMAGE}" -A arm64 -T ramdisk -C gzip -a 0x45000000 -e 0x45000000 \
        -n "Root file system" -d "${OUT}/rootfs-qemu.cpio.gz" "${UGZ}" | tail -1
    # rootfs.cpio.gz is not used by the boot; keep its symlink on the original.
    ln -sf "${PRISTINE_TARGET}" "${QEMU_LINK}"
    echo "   base=$(du -h "${BASE_GZ}" | cut -f1)  combined=$(du -h "${OUT}/rootfs-qemu.cpio.gz" | cut -f1)  uboot=$(du -h "${UGZ}" | cut -f1)"
    ;;
restore-qemu)
    [[ -f "${UGZ_ORIG}" ]] && { cp "${UGZ_ORIG}" "${UGZ}"; echo ">> restored ${UGZ}"; }
    ln -sf "${PRISTINE_TARGET}" "${QEMU_LINK}"
    echo ">> restored ${QEMU_LINK} -> $(readlink "${QEMU_LINK}")"
    ;;
*)
    echo "usage: covert-rootfs.sh {qemu|restore-qemu}" >&2
    exit 2
    ;;
esac
