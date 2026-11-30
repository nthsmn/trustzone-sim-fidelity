#!/usr/bin/env bash
# Prime+Count working-set sweep on the Blade 3 clusters, A55 and A76 (Fig. 3).
#
# Runs covert-channel on blade3-a55 and blade3-a76 over one grid, five runs per
# point. Each cluster keeps its setup's parameters (COVERT_BITS, COVERT_DEPTH,
# COVERT_CPU); only COVERT_KIB varies. The runs are sequential because the two
# clusters share the L3 and the DRAM. Rows go to
# benchmark/results/sweep-blade3-ws/<kib>/ (BENCH_RESULTS), not to results/bench.
#
# Usage (from the host, board reachable):  benchmark/tools/run-blade3-ws-sweep.sh
#   REPEAT (default 5) runs per point; KIBS overrides the grid.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=/dev/null
source "${SCRIPT_DIR}/../../env.sh" >/dev/null
cd "${ASILOMAR_ROOT}"

OUT="${ASILOMAR_ROOT}/benchmark/results/sweep-blade3-ws"; mkdir -p "${OUT}/_logs"
LOG="${OUT}/_logs/sweep-$(date +%Y%m%d-%H%M%S).log"
REPEAT="${REPEAT:-5}"
KIBS="${KIBS:-32 64 96 112 128 160 192 256 320 384 448 512 576 640 768 896 1024}"
for setup in blade3-a55 blade3-a76; do
  for kib in ${KIBS}; do
    clog="${OUT}/_logs/${setup}-${kib}.log"
    if BENCH_RESULTS="${OUT}/${kib}" timeout 1800 python3 benchmark/bench.py run --setup "${setup}" \
         --workload covert-channel --guest-env COVERT_KIB="${kib}" --repeat "${REPEAT}" >"${clog}" 2>&1; then
      echo "done   ${setup} ${kib} $(date -Is)" >>"${LOG}"
    else
      echo "FAILED ${setup} ${kib} (rc=$?) $(date -Is)" >>"${LOG}"
    fi
  done
done
echo "sweep finished $(date -Is)" >>"${LOG}"
