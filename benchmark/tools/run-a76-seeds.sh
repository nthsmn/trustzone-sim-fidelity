#!/usr/bin/env bash
# Prime+Count on the two gem5 O3·A76 configurations with four more seeds.
#
# At the 448 KiB working set of these setups the result depends on the seed, so
# Table IV reports the mean over five seeds: the setup's own row (seed 12345)
# and seeds 1 to 4 from this script. Only COVERT_SEED differs from that row.
# Rows go to benchmark/results/seeds-a76-448/<seed>/ (BENCH_RESULTS), not to
# results/bench.
#
# Usage (from the host):  benchmark/tools/run-a76-seeds.sh
#   PARALLEL (default 4) gem5 instances at a time.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=/dev/null
source "${SCRIPT_DIR}/../../env.sh" >/dev/null
cd "${ASILOMAR_ROOT}"

OUT="benchmark/results/seeds-a76-448"; mkdir -p "${OUT}/_logs"
LOG="${OUT}/_logs/seeds-$(date +%Y%m%d-%H%M%S).log"
PARALLEL="${PARALLEL:-4}"
run_point() {   # run_point <setup> <seed>
  local setup="$1" seed="$2" clog="${OUT}/_logs/${1}-${2}.log"
  echo "=== start ${setup} seed ${seed} $(date -Is)" >>"${LOG}"
  if timeout 7200 sim_env/scripts/dev-run.sh env BENCH_RESULTS="/work/${OUT}/${seed}" \
       python3 benchmark/bench.py run --setup "${setup}" --workload covert-channel \
       --guest-env COVERT_SEED="${seed}" </dev/null >"${clog}" 2>&1; then
    echo "    done   ${setup} seed ${seed} $(date -Is)" >>"${LOG}"
  else
    echo "    FAILED ${setup} seed ${seed} (rc=$?) $(date -Is)" >>"${LOG}"
  fi
}
export -f run_point; export OUT LOG
for seed in 1 2 3 4; do for s in gem5-o3-cpt-a76 gem5-o3-cpt-a76-wbclean; do echo "${s} ${seed}"; done; done \
  | xargs -P "${PARALLEL}" -L 1 bash -c 'run_point "$0" "$1"'
echo "finished $(date -Is)" >>"${LOG}"
