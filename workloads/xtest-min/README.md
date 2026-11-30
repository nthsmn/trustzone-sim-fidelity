# xtest-min: a benign workload that completes on every platform

A fixed, trimmed subset of the OP-TEE regression suite, run under the `pmustat`
PMU meter. It is small enough to finish on gem5 as well as on silicon, so the
same benign workload can be compared across all platforms. Its results are
those of the subset and should be reported as such, not as "xtest".

## Why a subset

The full `xtest` suite needs about 1100 s of guest time on silicon. A gem5
timing model runs several thousand times slower than the guest it simulates,
which puts the full suite at weeks of wall time, so `xtest` never completes
there. This subset needs about 5 s of guest time on a Cortex-A55, a few hours
on gem5.

## Contents

| Test | Subtests | Covers |
| --- | --- | --- |
| `regression_1001` | 3 | core self tests |
| `regression_1004` | 10 | TA invocation |
| `regression_1005` | 3 | session lifecycle |
| `regression_4001` | 570 | TEE Internal API crypto |
| total | 586 | |

Left out on purpose:

- `regression_1006` is dominated by storage and RPC round trips. It is slow,
  and its RPC allocation fails on some gem5 configurations, which would turn a
  slow row into a failed one.
- `regression_1013` (concurrent TAs) resets the i.MX 8M Mini. Leaving it out
  keeps the subset runnable on every board without an exception per board.

The subset is the same on every setup, because rows are comparable only if
they ran the same tests. `XTEST_MIN_ARGS` overrides it for experiments; leave
it unset for benchmark runs.

## Comparing counters

- Within one OP-TEE build the comparison is direct: two clusters of the same
  board run the same subtests and their instruction counts agree to about 1 %.
- Across OP-TEE builds it is not. An OP-TEE build that omits the core self
  tests `regression_1001.1` to `.3` reports 583 subtests, and instruction
  counts differ between builds. Compare platforms that run the same OP-TEE
  build, or state the difference.
- QEMU reports `pmu_instructions = 0` with `pmu_available = 1`: its cycle
  counter works and its instruction counter does not, so IPC is undefined
  there.

## Running

```sh
make bench-list                                   # available setups
make bench-run SETUP=<setup> WORKLOAD=xtest-min   # simulators, in the dev container

# hardware, from the host (credentials in benchmark/boards.env)
python3 benchmark/bench.py suite --setups <board setups> --workloads xtest-min --repeat 3
```

- Do not wrap a gem5 run in a shell `timeout` and do not pass
  `--timeout-minutes`, which can only shorten the run. The gem5 setups carry
  a long timeout so that a slow run that is still progressing is not cut.
- On big.LITTLE, set `COVERT_CPU` in the setup. `run.sh` passes it to
  `pmustat -c`, which selects the cluster whose PMU counts. Without it
  `pmustat` uses the PMU of the core it starts on; if the suite runs on the
  other cluster, the events are hardly ever scheduled and the counts are
  extrapolations. Check `mult` in the output: 1.00 means an exact count.
- `XTEST_PMU_EVENTS=0x11,0x08,0x03,0x01,0x17,0x10` selects six events that fit
  the counters of a Cortex-A53 without multiplexing; the default eight-event
  set multiplexes. `XTEST_NO_PMU=1` runs the subset without the meter.

## Metrics

The same as [`xtest`](../xtest/): `xtest_subtests`, `xtest_failed`, and the
`pmustat` counters (cycles, instructions, L1D/L1I refills, L2D refills, branch
mispredictions, L1D/L1I TLB refills). `pmu_available=0` marks a platform
without a PMU.
