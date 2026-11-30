#!/usr/bin/env bash
# Create a gem5 checkpoint of the booted TF-A + OP-TEE + Linux stack.
#
# The guest's S99checkpoint init script starts the TEE supplicant, waits for
# the system to go idle and calls `m5 --inst checkpoint`. The checkpoint is
# therefore taken before any workload runs, and every restore skips the boot.
#
# gem5 must restore a checkpoint under the object graph it was saved with.
# cpt_switch_fs.py always instantiates the TimingSimpleCPU boot cores, the
# switched-out O3 cores and the cache hierarchy, so a restore differs only by
# --switch-o3. The cache profile, the guest PMU setting and the initramfs
# must be the same at restore as at creation.
#
# Output: build/gem5-cpt/m5out[-PROFILE][-TAG]/cpt.<tick>/, symlinked as
#         build/gem5-cpt/cpt[-PROFILE]-latest[-TAG]
#
# Usage: make-gem5-checkpoint.sh
#   GEM5_CACHE_PROFILE  cache profile of cpt_switch_fs.py (default: default)
#   GEM5_WITH_PMU       1 exposes a guest PMU (default 0)
#   GEM5_CPT_TAG        selects rootfs-cpt-TAG.cpio and names the output
#   CPT_TIMEOUT         seconds to wait for the checkpoint (default 43200)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

gem5_bin="${GEM5_DIR}/build/${GEM5_ARCH}/gem5.${GEM5_VARIANT}"
cpt_dir="${ASILOMAR_BUILD}/gem5-cpt"
# A tag selects the matching tagged rootfs and gives the checkpoint its own
# m5out and symlink, so a new checkpoint does not replace an existing one.
CPT_TAG="${GEM5_CPT_TAG:-}"
initrd="${cpt_dir}/rootfs-cpt${CPT_TAG:+-${CPT_TAG}}.cpio"
config="${ASILOMAR_CONFIGS}/gem5/checkpoint/cpt_switch_fs.py"

# Each cache profile gets its own m5out and cpt-<profile>-latest symlink, so
# checkpoints for several profiles coexist.
PROFILE="${GEM5_CACHE_PROFILE:-default}"
if [[ "${PROFILE}" == "default" ]]; then
    m5out="${cpt_dir}/m5out"
    cpt_link="${cpt_dir}/cpt-latest"
else
    m5out="${cpt_dir}/m5out-${PROFILE}"
    cpt_link="${cpt_dir}/cpt-${PROFILE}-latest"
fi
if [[ -n "${CPT_TAG}" ]]; then
    m5out="${m5out}-${CPT_TAG}"
    cpt_link="${cpt_link}-${CPT_TAG}"
fi

[[ -x "${gem5_bin}" ]] || { echo "gem5 not built — run build-gem5.sh" >&2; exit 1; }
[[ -f "${cpt_dir}/binaries/fip.bin" && -f "${initrd}" ]] || {
    echo "checkpoint firmware/rootfs missing in ${cpt_dir} —" \
         "see docs/reproducing.md for how they are built" >&2; exit 1; }

rm -rf "${m5out}"
mkdir -p "${m5out}"

echo ">> Booting on the TimingSimpleCPU boot cores to the checkpoint point."
echo ">> (O3 cores are instantiated but switched out — identical config on restore.)"
echo ">> cache profile: ${PROFILE} (m5out=${m5out##*/}, link=${cpt_link##*/})"
log_file="${m5out}/gem5-stdout.log"
# GEM5_WITH_PMU defaults to 0. A checkpoint taken without the guest PMU cannot
# serve a setup that needs it: the restored guest reports pmu_available=0 and
# every PMU metric reads zero. Set GEM5_WITH_PMU=1 for those setups.
M5_PATH="${cpt_dir}" GEM5_DIR="${GEM5_DIR}" OPTEE_DIR="${OPTEE_DIR}" \
TFA_INITRD="${initrd}" GEM5_CACHE_PROFILE="${PROFILE}" \
GEM5_WITH_PMU="${GEM5_WITH_PMU:-0}" \
    "${gem5_bin}" -d "${m5out}" "${config}" \
    --workload ArmTrustedFirmware \
    --machine-type VExpress_GEM5_Foundation \
    --num-cores 4 --mem-size 2GiB \
    --checkpoint > "${log_file}" 2>&1 &
gem5_pid=$!

# Wait until the checkpoint is completely written before stopping gem5. The
# cpt.* directory appears before m5.cpt is flushed; the config prints
# "Checkpoint done." only after m5.checkpoint() returns.
deadline=$(( $(date +%s) + ${CPT_TIMEOUT:-43200} ))
while kill -0 "${gem5_pid}" 2>/dev/null; do
    if grep -q "Checkpoint done." "${log_file}" 2>/dev/null; then
        echo ">> Checkpoint fully written — stopping gem5."
        kill "${gem5_pid}"; wait "${gem5_pid}" 2>/dev/null || true
        break
    fi
    if (( $(date +%s) > deadline )); then
        echo "!! timeout waiting for checkpoint" >&2
        kill "${gem5_pid}"; wait "${gem5_pid}" 2>/dev/null || true
        exit 1
    fi
    sleep 10
done

cpt="$(ls -d "${m5out}"/cpt.* 2>/dev/null | sort | tail -1)"
[[ -n "${cpt}" ]] || { echo "!! no checkpoint produced" >&2; exit 1; }
# A truncated m5.cpt fails at restore. Its last line must be a [section] or a
# key=value pair.
[[ -s "${cpt}/m5.cpt" ]] || { echo "!! ${cpt}/m5.cpt missing or empty" >&2; exit 1; }
if ! tail -1 "${cpt}/m5.cpt" | grep -qE '^(\[.*\]|[^=]+=.*)$'; then
    echo "!! ${cpt}/m5.cpt looks truncated (last line: $(tail -1 "${cpt}/m5.cpt"))" >&2
    exit 1
fi
# Relative symlink: the harness resolves it on the host, where an absolute
# container path (/work/...) would dangle.
ln -sfn "$(basename "${m5out}")/$(basename "${cpt}")" "${cpt_link}"
echo ">> Checkpoint: ${cpt}"
echo ">> Symlinked:  ${cpt_link}"
