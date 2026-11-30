#!/usr/bin/env bash
# Build the firmware and rootfs used by the gem5 checkpoint workflow:
#   build/gem5-cpt/rootfs-cpt[-TAG].cpio  OP-TEE rootfs plus the m5 tool, the
#                                         S99checkpoint init script and the
#                                         workload binaries, padded to 96 MiB
#   build/gem5-cpt/binaries/bl1.bin       copied from build/gem5-tfa
#   build/gem5-cpt/binaries/fip.bin       gem5-tfa FIP whose HW_CONFIG DTB is
#                                         replaced by gem5-foundation-cpt.dts
#
# Run it after building the workloads, and again whenever the base rootfs, the
# m5 tool or a workload binary changes. Then run make-gem5-checkpoint.sh.
#
# Usage: build-gem5-checkpoint-fw.sh
#   GEM5_CPT_TAG  suffix for the rootfs file name (default: none)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

cpt_dir="${ASILOMAR_BUILD}/gem5-cpt"
WINDOW=$((96 * 1024 * 1024))   # must match linux,initrd-end in the cpt DTS
dts="${ASILOMAR_CONFIGS}/gem5/checkpoint/gem5-foundation-cpt.dts"
m5_tool="${GEM5_DIR}/util/m5/build/arm64/out/m5"
pristine="${OPTEE_DIR}/out-br/images/rootfs.cpio"
fiptool="$(find "${OPTEE_DIR}/trusted-firmware-a" -name fiptool -type f 2>/dev/null | head -1)"

mkdir -p "${cpt_dir}/binaries"

# 1. m5 guest tool (arm64) --------------------------------------------------
if [[ ! -x "${m5_tool}" ]]; then
    echo ">> Building the m5 guest tool (arm64)..."
    (cd "${GEM5_DIR}/util/m5" && scons "arm64.CROSS_COMPILE=${CROSS_COMPILE_AARCH64}" \
        build/arm64/out/m5)
fi

# 2. checkpoint rootfs = pristine + m5 + S99checkpoint, padded to WINDOW -----
echo ">> Building checkpoint rootfs..."
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp}"' EXIT
mkdir -p "${tmp}/usr/bin" "${tmp}/etc/init.d"
cp "${m5_tool}" "${tmp}/usr/bin/m5"; chmod 755 "${tmp}/usr/bin/m5"
cp "${SCRIPT_DIR}/../configs/gem5/checkpoint/S99checkpoint" \
   "${tmp}/etc/init.d/S99checkpoint"
chmod 755 "${tmp}/etc/init.d/S99checkpoint"

# Workload binaries and TAs from build/covert, if built. A restored guest only
# receives a shell script, so everything it runs must be in the initramfs.
covert_list=""
covert="${ASILOMAR_BUILD}/covert"
covert_ta="$(ls "${covert}"/*.ta 2>/dev/null | head -1 || true)"
if [[ -x "${covert}/covert_recv" && -n "${covert_ta}" ]]; then
    mkdir -p "${tmp}/lib/optee_armtz"
    cp "${covert}/covert_recv" "${tmp}/usr/bin/covert_recv"; chmod 755 "${tmp}/usr/bin/covert_recv"
    # Install every TA: covert_ta above is only an existence check.
    covert_list="usr/bin/covert_recv"
    for ta in "${covert}"/*.ta; do
        [[ -f "${ta}" ]] || continue
        cp "${ta}" "${tmp}/lib/optee_armtz/$(basename "${ta}")"
        chmod 444 "${tmp}/lib/optee_armtz/$(basename "${ta}")"
        covert_list="${covert_list}
lib/optee_armtz/$(basename "${ta}")"
    done
    if [[ -x "${covert}/covert_setrecv" ]]; then
        cp "${covert}/covert_setrecv" "${tmp}/usr/bin/covert_setrecv"; chmod 755 "${tmp}/usr/bin/covert_setrecv"
        covert_list="${covert_list}
usr/bin/covert_setrecv"
    fi
    # pmustat: PMU meter used by the xtest workloads.
    if [[ -x "${covert}/pmustat" ]]; then
        cp "${covert}/pmustat" "${tmp}/usr/bin/pmustat"; chmod 755 "${tmp}/usr/bin/pmustat"
        covert_list="${covert_list}
usr/bin/pmustat"
    fi
    # flushreload: Flush+Reload probe.
    if [[ -x "${covert}/flushreload" ]]; then
        cp "${covert}/flushreload" "${tmp}/usr/bin/flushreload"; chmod 755 "${tmp}/usr/bin/flushreload"
        covert_list="${covert_list}
usr/bin/flushreload"
    fi
    # Probes for evict-reload, cache-curve, spectre-v1, covert-shmline and
    # tee-timing. A missing binary is skipped; its workload then exits with
    # rc=127 in the guest.
    for probe in evictreload cachecurve spectrev1 shmline teetiming; do
        if [[ -x "${covert}/${probe}" ]]; then
            cp "${covert}/${probe}" "${tmp}/usr/bin/${probe}"
            chmod 755 "${tmp}/usr/bin/${probe}"
            covert_list="${covert_list}
usr/bin/${probe}"
        fi
    done
    echo ">> including covert channel: ${covert_list//$'\n'/ }"
fi

# GEM5_CPT_TAG writes the rootfs under a separate name. A checkpoint must be
# restored with the initramfs it was saved with, so rebuilding a rootfs in
# place invalidates the checkpoints taken from it.
TAG="${GEM5_CPT_TAG:-}"
rootfs="${cpt_dir}/rootfs-cpt${TAG:+-${TAG}}.cpio"
cp "${pristine}" "${rootfs}"
(cd "${tmp}" && printf 'usr/bin/m5\netc/init.d/S99checkpoint\n%s\n' "${covert_list}" | \
    grep -v '^$' | cpio -oA -H newc --quiet -F "${rootfs}" 2>/dev/null)
cur=$(stat -c%s "${rootfs}")
[[ "${cur}" -le "${WINDOW}" ]] || { echo "rootfs ${cur} > window ${WINDOW}" >&2; exit 1; }
dd if=/dev/zero bs=1 count=$((WINDOW - cur)) >> "${rootfs}" 2>/dev/null
echo ">> rootfs: ${rootfs} ($(stat -c%s "${rootfs}") bytes = 96 MiB window)"

# 3. FIP with the 96 MiB-window DTB swapped into HW_CONFIG -------------------
echo ">> Patching FIP HW_CONFIG with the 96 MiB-window DTB..."
dtc -I dts -O dtb -o "${tmp}/hw_config.dtb" "${dts}" 2>/dev/null
cp "${ASILOMAR_BUILD}/gem5-tfa/binaries/bl1.bin" "${cpt_dir}/binaries/bl1.bin"
cp "${ASILOMAR_BUILD}/gem5-tfa/binaries/fip.bin" "${cpt_dir}/binaries/fip.bin"
"${fiptool}" update --hw-config "${tmp}/hw_config.dtb" "${cpt_dir}/binaries/fip.bin"
echo ">> FIP: ${cpt_dir}/binaries/fip.bin"
echo ">> Done. Now run scripts/make-gem5-checkpoint.sh"
