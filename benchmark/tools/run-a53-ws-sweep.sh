#!/usr/bin/env bash
# Prime+Count working-set sweep on the two gem5 A53 configurations (Fig. 3).
#
# Runs covert-channel on gem5-timing-cpt-a53 (A53·clean-WB) and
# gem5-timing-cpt-a53-legacy (A53·default) over one grid of working-set sizes,
# with seed 7 and 150 bits per point. Rows go to
# benchmark/results/sweep-a53-ws/<kib>/ (BENCH_RESULTS), not to results/bench.
#
# Usage (from the host):  benchmark/tools/run-a53-ws-sweep.sh
#   PARALLEL (default 4) gem5 instances at a time; KIBS overrides the grid.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=/dev/null
source "${SCRIPT_DIR}/../../env.sh" >/dev/null
cd "${ASILOMAR_ROOT}"

OUT="benchmark/results/sweep-a53-ws"; mkdir -p "${OUT}/_logs"
LOG="${OUT}/_logs/sweep-$(date +%Y%m%d-%H%M%S).log"
PARALLEL="${PARALLEL:-4}"
KIBS="${KIBS:-64 128 192 256 320 384 448 512 576 640 768 896 1024}"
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
for k in ${KIBS}; do for s in gem5-timing-cpt-a53 gem5-timing-cpt-a53-legacy; do echo "${s} ${k}"; done; done \
  | xargs -P "${PARALLEL}" -L 1 bash -c 'run_point "$0" "$1"'
echo "sweep finished $(date -Is)" >>"${LOG}"
