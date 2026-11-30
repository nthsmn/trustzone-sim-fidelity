#!/usr/bin/env bash
# Build gem5 for Arm full-system simulation, with the PMU patch the study needs.
#
# configs/gem5/patches/*.patch are applied to the source tree first (skipped
# when already applied). The binary is then copied to
# build/gem5-builds/pmufix/gem5.opt, the path every gem5 setup in
# benchmark/setups.toml pins, so a later rebuild of the source tree cannot
# silently change the simulator behind stored results.
#
# Usage: build-gem5.sh
#   GEM5_ARCH    (default ARM)      ISA to build
#   GEM5_VARIANT (default opt)      debug | opt | fast
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

[[ -d "${GEM5_DIR}" ]] || { echo "gem5 sources not found — run fetch-sources.sh gem5" >&2; exit 1; }

cd "${GEM5_DIR}"
for p in "${ASILOMAR_CONFIGS}"/gem5/patches/*.patch; do
    [[ -f "${p}" ]] || continue
    if git apply --reverse --check "${p}" 2>/dev/null; then
        echo ">> patch already applied: $(basename "${p}")"
    elif git apply --check "${p}" 2>/dev/null; then
        echo ">> applying $(basename "${p}")"
        git apply "${p}"
    else
        echo "!! $(basename "${p}") does not apply to ${GEM5_DIR} (expected gem5 ${GEM5_REF})" >&2
        exit 1
    fi
done

target="build/${GEM5_ARCH}/gem5.${GEM5_VARIANT}"
echo ">> Building gem5: ${target} with -j${NPROC}"

# --install-hooks: install the git style hook non-interactively (no prompt)
scons --install-hooks "${target}" -j "${NPROC}"

pinned="${ASILOMAR_BUILD}/gem5-builds/pmufix"
mkdir -p "${pinned}"
cp "${target}" "${pinned}/gem5.${GEM5_VARIANT}"

echo ">> gem5 binary: ${GEM5_DIR}/${target}"
echo ">> pinned copy: ${pinned}/gem5.${GEM5_VARIANT}"
