# Published data

`benchmark/results/` holds the runs behind the paper's tables and figures, as written by
`benchmark/bench.py`, reduced to the parsed records and the guest's console output. gem5's own output
directories (`stats.txt`, `config.ini`, host logs) are not included.

## Layout

```
benchmark/results/
├── bench/<workload>/<setup>/     main rows: Table IV, Table V, Fig. 4, Fig. 5
├── sweep-a53-ws/<kib>/…          Prime+Count working-set sweeps of Fig. 3: gem5 A53 geometry
├── sweep-stock-ws/<kib>/…        gem5 Stock geometry, in-order
├── sweep-o3-ws/<kib>/…           gem5 Stock geometry, O3
├── sweep-a76-ws/<kib>/…          gem5 A76 geometry, O3
├── sweep-blade3-ws/<kib>/…       RK3588 A55 and A76 (5 runs per point)
├── silicon-sweeps/*.csv          RPi3 and i.MX8MM sweeps, per-point summaries
├── seeds-a76-448/<seed>/…        Prime+Count on the A76 geometry at 448 KiB, four more seeds
├── covert-set-inputs/<run>/…     set placement, runs with a varied input
└── tee-timing-a53-default/…      architectural timing, A53 · default
```

Below the first level every folder repeats the pattern `<workload>/<setup>/`. Setup ids are explained
in [platforms.md](platforms.md).

## One row

```
<workload>/<setup>/
├── aggregate.json     per-metric mean, population sd, n and the individual values
├── run.json           one run: parsed metrics, launch command, checkpoint, clock
├── run.env            environment exported to the workload (working set, seed, ...)
├── console.log        guest console between the workload's markers (QEMU, boards)
├── m5out/system.terminal   the same for gem5
└── rep-<k>/           the same files per repetition, when the row has several
```

`run.json` records what is needed to identify a run: for gem5 the cache profile, the writeback and PMU
variables, the binary and the checkpoint it restored; for a board the core frequency and governor
sampled at the start. Absolute paths were made relative to the repository and board addresses
replaced by `<board-ip>`; values were not edited. The folders `covert-set-inputs/` and
`tee-timing-a53-default/` were named for publication, so some stored paths show their earlier names. Paths starting with `/work/` are inside the dev
container.

Metric values in `run.json` are the strings the workload printed. A metric is declared by a regular
expression in the workload's `meta.toml`; `gem5.*` entries are read from gem5's statistics by the
harness.

## Metrics used by the paper

| workload | metric | meaning |
| --- | --- | --- |
| `covert-channel` (Prime+Count) | `refill_heldout_acc` | bits decoded from L2 refill counts, threshold learned on the first half of the message, scored on the second (%; chance 50) |
| | `refill_cohens_d` | Cohen's d between the refill counts of the two bit classes |
| | `refill_mean0`, `refill_mean1` | mean refills per class; both 0 means the counter is dead |
| `flush-reload`, `evict-reload`, `covert-shmline` | `time_heldout_acc`, `time_cohens_d` | the same two statistics on the reload time |
| `flush-reload` | `flush_works`, `t_hit`, `t_miss` | gate: a flushed line reloads measurably slower than a resident one |
| `evict-reload` | `evict_works` | gate: the eviction removes the line |
| `covert-shmline` | `ctrl_outside_acc`, `ctrl_noinvoke_acc` | control arms: probe outside both footprints, TA not invoked (must stay at chance) |
| `covert-set` | `follow_delta`, `global_sd` | set-placement signal and noise; their ratio is compared with the no-signal threshold of the L2 geometry |
| `tee-timing` | `slope_ticks_per_iter`, `cntfrq_hz`, `tee_time_works` | counter ticks per secure-world iteration, tick frequency, gate: the clock resolves the secure loop |
| `spectre-v1` | `bytes_recovered`, `readout_works` | secret bytes recovered out of 8; gate: the cache readout distinguishes touched from untouched |
| `xtest`, `xtest-min` | `xtest_subtests`, `xtest_failed` | subtests run and failed |
| all PMU workloads | `pmu_available` | the guest could open the PMU events |

How these become verdicts (band, almost, gate, over-read) is in `analysis/tables.py`.

## Notes on specific folders

- **Checkpoint twins.** For the Stock and O3 Stock configurations, the Prime+Count, set-placement and
  timing rows are stored under the `-pmu2` setup of the same configuration, and A53 · clean-WB timing
  under `gem5-timing-cpt-a53-pmu2` (see [platforms.md](platforms.md)).
- **`silicon-sweeps/`.** The RPi3 (3 runs per point, 600 MHz) and i.MX8MM (1 run per point) sweeps were
  driven by a script that kept only each point's accuracy and effect size; there are no per-run logs
  for these two curves. The fixed-working-set rows of the same boards under `bench/` are complete.
- **`seeds-a76-448/`.** Seeds 1 to 4, 100 bits; Table IV pools them with the main row (seed 12345).
- **`covert-set-inputs/`.** gem5 restores are deterministic, so extra set-placement samples were
  obtained by changing the delivered script: `COVERT_NOOP`, an exported variable nothing reads, takes
  values of different content and length (see each run's `run.env`). `geomfix` and `ov-*` also pass the
  receiver the L2 geometry explicitly, `noov-*` do not. The `h2-excl-*` and `h11-cwb-*` runs are
  Stock · default and Stock · clean-WB, all others A53 · clean-WB. Values of the same length reproduce
  each other exactly; the analysis keeps distinct outcomes only, which is why the detection counts in
  Table IV have different denominators.
- **`tee-timing-a53-default/`.** The A53 geometry with clean writeback off, on the checkpoint that
  carries the timing TA; it is the A53 · default cell of the timing row.
- **gem5 `n`.** Most gem5 rows have one run, or several identical ones, for the reason above.
