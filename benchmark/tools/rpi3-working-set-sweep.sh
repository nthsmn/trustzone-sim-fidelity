#!/bin/bash
# Prime+Count working-set sweep on the Raspberry Pi 3 (setup rpi3-a53).
#
# Runs covert-channel at each working-set size, three runs per point, and
# prints the mean accuracy, effect size and throughput. Every point writes to
# the same result directory, so the values are parsed from the harness output;
# the last step re-runs the setup's own working set (n = 5) so that the stored
# row is the regular one again.
#
# Usage (from the host, board reachable):  benchmark/tools/rpi3-working-set-sweep.sh
set -u; cd "$(dirname "${BASH_SOURCE[0]}")/../.." || exit 1
set -a; source benchmark/boards.env 2>/dev/null; set +a
export PI_PASS
echo "KiB  acc%   d      bps"
for K in 64 128 192 256 320 384 448 512 640 768 896; do
  out=$(timeout 600 python3 benchmark/bench.py run --setup rpi3-a53 \
        --workload covert-channel --repeat 3 --guest-env "COVERT_KIB=$K" \
        </dev/null 2>&1 | grep -oE "'refill_heldout_acc': '[0-9.]+'|'refill_cohens_d': '[-0-9.]+'|'throughput_bps': '[0-9.]+'")
  acc=$(echo "$out" | grep refill_heldout | grep -oE '[0-9.]+' | awk '{s+=$1;n++} END{if(n)printf "%.1f",s/n}')
  d=$(echo "$out"   | grep refill_cohens  | grep -oE '[-0-9.]+' | awk '{s+=$1;n++} END{if(n)printf "%.2f",s/n}')
  bps=$(echo "$out" | grep throughput     | grep -oE '[0-9.]+' | awk '{s+=$1;n++} END{if(n)printf "%.0f",s/n}')
  printf '%-4s %-6s %-6s %s\n' "$K" "${acc:--}" "${d:--}" "${bps:--}"
done
echo "=== restoring the 448 KiB row (n=5) ==="
timeout 600 python3 benchmark/bench.py run --setup rpi3-a53 --workload covert-channel \
    --repeat 5 </dev/null 2>&1 | grep -cE 'OK  in' | sed 's/^/  ok runs: /'
echo "SWEEP DONE $(date -Is)"
