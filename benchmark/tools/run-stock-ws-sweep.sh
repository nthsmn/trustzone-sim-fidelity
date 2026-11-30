#!/usr/bin/env bash
# Prime+Count working-set sweep on a set of gem5 setups (Fig. 3).
#
# The driver of run-a53-ws-sweep.sh with the setups and the output directory as
# variables: seed 7, 150 bits per point. The grid adds 960 KiB (the working set
# of the Stock setups) and two sizes past the 1 MiB Stock L2. Rows go to
# ${OUT}/<kib>/ (BENCH_RESULTS), not to results/bench. Do not run two instances
# on the same OUT.
#
# Usage (from the host), one invocation per pair of configurations:
#   SETUPS="gem5-timing-cpt-pmu2 gem5-timing-cpt-pmu2-wbclean" OUT=benchmark/results/sweep-stock-ws \
#     benchmark/tools/run-stock-ws-sweep.sh
#   SETUPS="gem5-o3-cpt-pmu2 gem5-o3-cpt-pmu2-wbclean" OUT=benchmark/results/sweep-o3-ws \
#     benchmark/tools/run-stock-ws-sweep.sh
#   SETUPS="gem5-o3-cpt-a76 gem5-o3-cpt-a76-wbclean" OUT=benchmark/results/sweep-a76-ws \
#     benchmark/tools/run-stock-ws-sweep.sh
#   PARALLEL (default 4) gem5 instances at a time; KIBS overrides the grid.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=/dev/null
source "${SCRIPT_DIR}/../../env.sh" >/dev/null
cd "${ASILOMAR_ROOT}"

SETUPS="${SETUPS:?set SETUPS, e.g. SETUPS=\"gem5-timing-cpt-pmu2 gem5-timing-cpt-pmu2-wbclean\"}"
OUT="${OUT:?set OUT (relative to the repo root), e.g. OUT=benchmark/results/sweep-stock-ws}"
mkdir -p "${OUT}/_logs"
LOG="${OUT}/_logs/sweep-$(date +%Y%m%d-%H%M%S).log"
PARALLEL="${PARALLEL:-4}"
KIBS="${KIBS:-64 128 192 256 320 384 448 512 576 640 768 896 960 1024 1280 1536}"
run_point() {   # run_point <setup> <kib>
  local setup="$1" kib="$2" clog="${OUT}/_logs/${1}-${2}.log"
  echo "=== start ${setup} ${kib} $(date -Is)" >>"${LOG}"
  if timeout 7200 sim_env/scripts/dev-run.sh env BENCH_RESULTS="/work/${OUT}/${kib}" \
       python3 benchmark/bench.py run --setup "${setup}" --workload covert-channel \
       --guest-env COVERT_KIB="${kib}" --guest-env COVERT_SEED=7 --guest-env COVERT_BITS=150 \
       </dev/null >"${clog}" 2>&1; then
    echo "    done   ${setup} ${kib} $(date -Is)" >>"${LOG}"
  else
    echo "    FAILED ${setup} ${kib} (rc=$?) $(date -Is)" >>"${LOG}"
  fi
}
export -f run_point; export OUT LOG
echo "sweep start $(date -Is) SETUPS=${SETUPS} KIBS=${KIBS} PARALLEL=${PARALLEL}" >>"${LOG}"
for k in ${KIBS}; do for s in ${SETUPS}; do echo "${s} ${k}"; done; done \
  | xargs -P "${PARALLEL}" -L 1 bash -c 'run_point "$0" "$1"'
echo "sweep finished $(date -Is)" >>"${LOG}"
