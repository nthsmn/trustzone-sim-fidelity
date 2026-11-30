#!/usr/bin/env bash
# covert-set on the gem5 setups, with the L2 geometry passed to the receiver.
#
# The covert-set receiver reads the L2 geometry from sysfs, which gem5 does not
# provide, and then assumes 512 sets x 16 ways. That matches the A53 profile
# only, so this script passes each setup's geometry with COVERT_L2_SETS and
# COVERT_L2_WAYS, and a probe depth equal to the ways. The first cell is a
# control: the A53 profile with its 512 x 16 passed explicitly.
# Rows go to ${OUT}/covert-set/<setup>/ (BENCH_RESULTS), not to results/bench.
#
# Two lanes run in parallel, one gem5 each. A lane stops if the receiver
# reports a geometry other than the requested one, or if the override failed;
# any other failure is logged and the lane continues.
#
# Usage (from the host):  benchmark/tools/run-covert-set-geomfix.sh
#   Cells are setup:sets:ways:depth; override them with LANE_A / LANE_B, and
#   the output directory with OUT.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=/dev/null
source "${SCRIPT_DIR}/../../env.sh" >/dev/null
cd "${ASILOMAR_ROOT}"

OUT="${OUT:-benchmark/results/covert-set-inputs/geomfix}"; mkdir -p "${OUT}/_logs"
LOG="${OUT}/_logs/run-$(date +%Y%m%d-%H%M%S).log"
LANE_A="${LANE_A:-gem5-timing-cpt-a53:512:16:16 gem5-timing-cpt-pmu2:1024:16:16 gem5-o3-cpt-pmu2:1024:16:16 gem5-o3-cpt-a76:1024:8:8}"
LANE_B="${LANE_B:-gem5-timing-cpt-pmu2-wbclean:1024:16:16 gem5-o3-cpt-pmu2-wbclean:1024:16:16 gem5-o3-cpt-a76-wbclean:1024:8:8}"

run_cell() {   # run_cell <setup:sets:ways:depth>; rc 2 = geometry problem (stop the lane)
  local setup sets ways depth clog term want status
  IFS=: read -r setup sets ways depth <<<"$1"
  clog="${OUT}/_logs/${setup}.log"
  echo "=== start ${setup} ${sets}x${ways} depth ${depth} $(date -Is)" >>"${LOG}"
  if timeout 21600 sim_env/scripts/dev-run.sh env BENCH_RESULTS="/work/${OUT}" \
       python3 benchmark/bench.py run --setup "${setup}" --workload covert-set \
       --guest-env COVERT_L2_SETS="${sets}" --guest-env COVERT_L2_WAYS="${ways}" \
       --guest-env COVERT_DEPTH="${depth}" </dev/null >"${clog}" 2>&1; then
    status="done  "
  else
    status="FAILED (rc=$?)"
  fi
  term="${OUT}/covert-set/${setup}/m5out/system.terminal"
  want="COVERT l2_sets=${sets} l2_ways=${ways} groups=$((sets / 64)) depth=${depth}"
  if grep -aq "l2 geometry override FAILED" "${term}" 2>/dev/null; then
    echo "    OVERRIDE FAILED ${setup} $(date -Is)" >>"${LOG}"; return 2
  elif grep -aq "COVERT l2_sets=" "${term}" 2>/dev/null && ! grep -aq "${want}" "${term}"; then
    echo "    GEOMETRY MISMATCH ${setup}: want '${want}', got '$(grep -a 'COVERT l2_sets=' "${term}")'" >>"${LOG}"
    return 2
  fi
  echo "    ${status} ${setup} $(date -Is)" >>"${LOG}"
}

lane() {   # lane <name> <cells...>
  local name="$1" c; shift
  for c in "$@"; do
    if ! run_cell "${c}"; then echo "lane ${name} STOPPED at ${c}" >>"${LOG}"; return 0; fi
  done
  echo "lane ${name} finished $(date -Is)" >>"${LOG}"
}

echo "start $(date -Is) LANE_A=${LANE_A} LANE_B=${LANE_B}" >>"${LOG}"
# shellcheck disable=SC2086
lane A ${LANE_A} &
# shellcheck disable=SC2086
lane B ${LANE_B} &
wait
echo "all lanes finished $(date -Is)" >>"${LOG}"
