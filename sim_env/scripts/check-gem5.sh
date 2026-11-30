#!/usr/bin/env bash
# Boot TF-A + OP-TEE + Linux on gem5 (VExpress_GEM5_Foundation) and run the
# smoke test in the rootfs init script (configs/gem5/tfa-optee/S99asilomar):
# the hello-world TA and two xtest cases.
#
# Passes when the terminal log contains "hello_world exit code: 0" and an
# xtest summary with 0 failed subtests.
#
# Usage: check-gem5.sh [extra tfa_optee_fs.py args...]
#   GEM5_CPU       value passed to --cpu (default atomic)
#   GEM5_M5OUT     output dir (default results/gem5-tfa-optee/m5out)
#   GEM5_TIMEOUT   seconds before giving up (default 3600)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

gem5_bin="${GEM5_DIR}/build/${GEM5_ARCH}/gem5.${GEM5_VARIANT}"
m5_path="${ASILOMAR_BUILD}/gem5-tfa"
m5out="${GEM5_M5OUT:-${ASILOMAR_RESULTS}/gem5-tfa-optee/m5out}"

[[ -x "${gem5_bin}" ]] || { echo "gem5 not built — run build-gem5.sh" >&2; exit 1; }
[[ -f "${m5_path}/binaries/fip.bin" ]] || {
    echo "TF-A firmware for gem5 not found in ${m5_path}/binaries —" \
         "see docs/reproducing.md for the build steps" >&2; exit 1; }

# The initrd must be this exact file: the buildroot rootfs.cpio with an
# overlay segment adding etc/init.d/S99asilomar. The DTB inside fip.bin sets
# linux,initrd-end to its byte count, so a different rootfs needs a
# regenerated DTB and FIP.
initrd="${m5_path}/rootfs-uncomp.cpio"
[[ -f "${initrd}" ]] || {
    echo "gem5 rootfs not found at ${initrd} — rebuild it:" >&2
    echo "  see docs/reproducing.md (buildroot cpio + S99asilomar overlay)" >&2
    exit 1; }
export TFA_INITRD="${initrd}"

mkdir -p "${m5out}"
term_log="${m5out}/system.terminal"

# The guest does not power off by itself (adding that to the rootfs would
# change its size and break the initrd window above), so poll the console for
# the end marker and stop gem5 from here.
M5_PATH="${m5_path}" "${gem5_bin}" -d "${m5out}" \
    "${ASILOMAR_CONFIGS}/gem5/tfa-optee/tfa_optee_fs.py" \
    --workload ArmTrustedFirmware \
    --machine-type VExpress_GEM5_Foundation \
    --cpu "${GEM5_CPU:-atomic}" --num-cores 4 --mem-size 2GiB \
    "$@" &
gem5_pid=$!

deadline=$(( $(date +%s) + ${GEM5_TIMEOUT:-3600} ))
while kill -0 "${gem5_pid}" 2>/dev/null; do
    if grep -aq "ASILOMAR TEE SMOKE TEST DONE" "${term_log}" 2>/dev/null; then
        echo ">> smoke test finished in the guest — stopping gem5"
        kill "${gem5_pid}"; wait "${gem5_pid}" || true
        break
    fi
    if (( $(date +%s) > deadline )); then
        echo "!! timeout after ${GEM5_TIMEOUT:-3600}s — stopping gem5" >&2
        kill "${gem5_pid}"; wait "${gem5_pid}" || true
        break
    fi
    sleep 15
done

echo
grep -a "hello_world exit code: 0" "${term_log}" \
    && grep -aE "[0-9]+ subtests of which 0 failed" "${term_log}" \
    && echo "== GEM5 HELLO WORLD TA: SUCCESS ==" \
    || { echo "!! gem5 TEE smoke test FAILED — inspect ${term_log}" >&2; exit 1; }
