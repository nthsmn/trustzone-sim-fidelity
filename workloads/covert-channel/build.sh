#!/usr/bin/env bash
# Build the guest binaries of the workloads: the two TAs and the static
# normal-world probes.
#
# Runs inside the dev container (paths resolve under /work):
#   docker compose run --rm dev ./workloads/covert-channel/build.sh
# or `make covert-build` from the host.
#
# Outputs to sim_env/build/covert/:
#   9b31f7aa-32c2-4d27-a271-551100223344.ta   Prime+Count sender TA (signed)
#   7c9d1e55-4b3a-4f27-9e11-aa0099887766.ta   timing TA (signed)
#   covert_recv      Prime+Count receiver
#   covert_setrecv   set-resolved receiver
#   shmline          shared-line receiver
#   teetiming        secure-world timing probe
#   flushreload      Flush+Reload probe
#   evictreload      Evict+Reload probe
#   cachecurve       memory-hierarchy visibility curve
#   spectrev1        Spectre v1 probe
#   pmustat          perf_event_open PMU meter
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../env.sh
source "${SCRIPT_DIR}/../../env.sh"

OUT="${ASILOMAR_BUILD}/covert"
mkdir -p "${OUT}"

# TA dev kit and cross toolchain (the ones OP-TEE OS was built with).
TA_DEV_KIT_DIR="${TA_DEV_KIT_DIR:-${OPTEE_DIR}/optee_os/out/arm/export-ta_arm64}"
TA_CROSS="${OPTEE_DIR}/toolchains/aarch64/bin/aarch64-none-linux-gnu-"
if [[ ! -d "${TA_DEV_KIT_DIR}" ]]; then
    echo "!! TA dev kit not found: ${TA_DEV_KIT_DIR}" >&2
    echo "   Build the OP-TEE stack first (make optee)." >&2
    exit 1
fi
# Fall back to a PATH compiler if the in-tree toolchain is absent.
command -v "${TA_CROSS}gcc" >/dev/null 2>&1 || TA_CROSS="aarch64-none-linux-gnu-"
command -v "${TA_CROSS}gcc" >/dev/null 2>&1 || TA_CROSS="aarch64-linux-gnu-"

echo ">> Building sender TA (dev kit: ${TA_DEV_KIT_DIR})"
make -C "${SCRIPT_DIR}/ta" -B \
    TA_DEV_KIT_DIR="${TA_DEV_KIT_DIR}" \
    CROSS_COMPILE="${TA_CROSS}" \
    CROSS_COMPILE64="${TA_CROSS}" \
    O="${OUT}/ta-build" >/dev/null
cp "${OUT}/ta-build"/*.ta "${OUT}/" 2>/dev/null || \
    cp "${SCRIPT_DIR}/ta"/*.ta "${OUT}/"
echo "   -> $(ls "${OUT}"/*.ta)"

# Timing TA (tee-timing). Its UUID differs from the Prime+Count sender's, so
# both TAs can be installed in /lib/optee_armtz at once.
if [[ -d "${SCRIPT_DIR}/ta-timing" ]]; then
    echo ">> Building timing TA"
    make -C "${SCRIPT_DIR}/ta-timing" -B \
        TA_DEV_KIT_DIR="${TA_DEV_KIT_DIR}" \
        CROSS_COMPILE="${TA_CROSS}" \
        CROSS_COMPILE64="${TA_CROSS}" \
        O="${OUT}/ta-timing-build" >/dev/null
    cp "${OUT}/ta-timing-build"/*.ta "${OUT}/" 2>/dev/null || \
        cp "${SCRIPT_DIR}/ta-timing"/*.ta "${OUT}/"
    echo "   -> $(ls "${OUT}"/7c9d1e55-*.ta 2>/dev/null || echo '(timing TA not produced)')"
fi

# Probes and PMU meter: static aarch64, so they do not depend on the guest's
# libc. pmustat is a general meter but shares this build and the rootfs
# injection path.
RECV_CROSS="${RECV_CROSS:-aarch64-linux-gnu-}"
for recv in covert_recv covert_setrecv pmustat flushreload shmline \
            teetiming evictreload cachecurve spectrev1; do
    echo ">> Building ${recv} (static, ${RECV_CROSS}gcc)"
    "${RECV_CROSS}gcc" -Wall -O2 -static \
        -o "${OUT}/${recv}" \
        "${SCRIPT_DIR}/src/${recv}.c" -lm
    "${RECV_CROSS}strip" "${OUT}/${recv}" 2>/dev/null || true
done

echo
echo ">> Artifacts in ${OUT}:"
ls -la "${OUT}"/*.ta "${OUT}/covert_recv" "${OUT}/covert_setrecv" \
    "${OUT}/pmustat" "${OUT}/flushreload" \
    "${OUT}/evictreload" "${OUT}/cachecurve" "${OUT}/spectrev1"
file "${OUT}/pmustat" 2>/dev/null || true
