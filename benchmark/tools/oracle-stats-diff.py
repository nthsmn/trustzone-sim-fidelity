#!/usr/bin/env python3
"""Compare the two gem5 statistics windows of a covert-oracle run.

Usage: oracle-stats-diff.py <m5out/stats.txt>

The workload resets gem5's statistics before each batch of invocations and
dumps them after it, so each section of stats.txt holds the L2 misses of one
batch. The last two sections are the loud and the quiet batch."""
import sys, re
from pathlib import Path
f = Path(sys.argv[1]).read_text(errors="replace")
secs = f.split("---------- Begin Simulation Statistics ----------")[1:]
KEYS = ["system.cpu_cluster0.l2.demandMisses::total",
        "system.cpu_cluster0.l2.overallMisses::total",
        "system.cpu_cluster0.l2.InvalidateReq.mshrMisses::total",
        "simTicks", "system.cpu_cluster0.l2.demandMisses::cpu_cluster0.cpus2.data"]
def grab(sec, key):
    for line in sec.splitlines():
        p = line.split()
        if p and p[0] == key:
            return float(p[1])
    return None
print(f"{len(secs)} stat sections")
for i, sec in enumerate(secs):
    vals = {k: grab(sec, k) for k in KEYS}
    print(f"\n-- section {i} --")
    for k, v in vals.items():
        print(f"  {k.split('.')[-1] if '.' in k else k:40s} {v}")
if len(secs) >= 2:
    a, b = secs[-2], secs[-1]  # loud, then quiet
    print("\n== LOUD(sec -2) vs QUIET(sec -1) ==")
    for k in KEYS:
        va, vb = grab(a, k), grab(b, k)
        if va is not None and vb is not None:
            print(f"  {k.split('l2.')[-1]:45s} loud={va:14.0f} quiet={vb:14.0f} ratio={va/vb if vb else float('nan'):.3f}")
