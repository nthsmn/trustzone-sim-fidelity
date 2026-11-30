# Platforms and setups

A setup is one entry of `benchmark/setups.toml`: a simulator configuration or a board. This page maps
the names used in the paper to setup ids and records what each gem5 configuration needs to be valid.

## Silicon

| paper | setup | core | L1D | L2 | L3 | OP-TEE |
| --- | --- | --- | --- | --- | --- | --- |
| RPi3 | `rpi3-a53` | Cortex-A53 | 32K/4w | 512K/16w | none | 4.10, separate build |
| i.MX8MM | `imx8mm-a53` | Cortex-A53 | 32K/4w | 512K/16w | none | 4.9, image from `optee_images/` |
| RK3588 A55 | `blade3-a55` | Cortex-A55 | 32K/4w | 128K/4w | 3M/12w | vendor |
| RK3588 A76 | `blade3-a76` | Cortex-A76 | 64K/4w | 512K/8w | 3M/12w | vendor |

The i.MX8MM shares its OP-TEE lineage with the simulated guest, which makes it the reference for
counter comparisons. The RPi3 is pinned at 600 MHz; the other cores' frequency is sampled per run.
The two RK3588 clusters are selected with `COVERT_CPU` (cpu 2 for the A55, cpu 6 for the A76).

## QEMU

QEMU 10.1.0, TCG, booting the OP-TEE `qemu_v8` stack (OP-TEE 4.10, TF-A v2.14, Linux 6.18).

| paper | setup | difference |
| --- | --- | --- |
| TCG | `qemu-func` | `-cpu max` |
| `a53` | `qemu-a53` | `-cpu cortex-a53` |
| `icount` | `qemu-icount` | `-icount shift=0,sleep=off` (virtual time) |
| host controls | `qemu-a53-icount`, `qemu-a53-hostthrash`, `qemu-a53-hostspin` | `qemu-a53` under virtual time, a host cache thrasher, a host CPU spinner |

QEMU models no cache. Its PMU interface is present but the cache events read 0, so the counter-based
workloads report a dead counter rather than a null. Any timing difference it shows on a cache channel
comes from the host: the shared-line result of `qemu-a53` disappears under `-icount` and when the
host's last-level cache is polluted, and stays when the host is merely busy.

## gem5

gem5 v25.1.0.1 with one patch, full-system `VExpress_GEM5_Foundation`, four cores at 4 GHz, latencies
at gem5 defaults, same guest as QEMU with the FVP port of OP-TEE. One configuration script,
`sim_env/configs/gem5/checkpoint/cpt_switch_fs.py`, builds every variant.

A configuration is a cache geometry times the writeback setting, on the in-order CPU
(TimingSimpleCPU) or after a switch to O3:

| paper | setup | CPU | L1D | L2 | writeback_clean |
| --- | --- | --- | --- | --- | --- |
| Stock · default | `gem5-timing-cpt` | in-order | 32K/2w | 1M/16w LRU, mostly exclusive | L1D off |
| Stock · clean-WB | `gem5-timing-cpt-wbclean` | in-order | same | same | L1D on |
| A53 · default | `gem5-timing-cpt-a53-legacy` | in-order | 32K/4w | 512K/16w random, mostly exclusive | L1D off |
| A53 · clean-WB | `gem5-timing-cpt-a53` | in-order | same | same | L1D on |
| O3 · Stock · default | `gem5-o3-cpt` | O3 | 32K/2w | 1M/16w LRU, mostly exclusive | L1D off |
| O3 · Stock · clean-WB | `gem5-o3-cpt-wbclean` | O3 | same | same | L1D on |
| O3 · A76 · default | `gem5-o3-cpt-a76` | O3 | 64K/4w | 512K/8w LRU, mostly inclusive; L3 3M/12w mostly exclusive | L2 off |
| O3 · A76 · clean-WB | `gem5-o3-cpt-a76-wbclean` | O3 | same | same | L2 on |

Stock is the cache hierarchy of gem5's Arm example configuration. The `-pmu2` setups
(`gem5-timing-cpt-pmu2[-wbclean]`, `gem5-o3-cpt-pmu2[-wbclean]`, `gem5-timing-cpt-a53-pmu2`) are the
same configurations restored from a checkpoint that carries the guest PMU node and the timing TA; the
rows that need either (Prime+Count, set placement, architectural timing) were measured there.

### What a valid configuration needs

**Clean writeback in front of an exclusive cache.** A mostly exclusive cache in gem5 does not allocate
on a demand fill; a line enters it only when the level above evicts it. With `writeback_clean` off,
the level above writes back dirty lines only and drops clean ones, so data that is only read never
occupies the exclusive level. gem5's Arm example pairs an exclusive L2 with an L1D that has
`writeback_clean` off. A cross-world channel whose sender only reads, like Prime+Count, then returns a
clean null while every miss counter looks healthy. The configuration script refuses this pairing
unless `GEM5_ALLOW_BROKEN_CACHE=1` is set, which is how the "default" columns are produced. On the A76
geometry the L2 is inclusive, so either L1D setting is valid and the writeback axis is the L2's into
the exclusive L3.

**An occupancy check.** The `covert-oracle` workload runs the receiver with the sender pinned to bit 0
and then without any invocation, with a gem5 statistics dump after each. In `stats.txt`, the L2 misses
per requestor of each window and `l2.tags.occupancies` show directly whether the sender's footprint
reaches the L2 and whether the receiver's data holds any of its blocks.
`benchmark/tools/oracle-stats-diff.py` prints the two windows side by side.

**The PMU patch.** `sim_env/configs/gem5/patches/pmu-preserve-counter-on-reattach.patch` keeps a
running counter's value when it is detached and re-attached. Without it every secure-world entry adds
2^31 to a perf event total. The guest must also program no more events than the model implements: the
workloads use six programmable events.

**Interrupts after the switch to O3.** The O3 cores are created switched out, in a second cluster.
They must carry the same socket id as the boot cores; with a different one, software-generated
interrupts between cores are dropped after `m5.switchCpus()` and the guest stalls or completes TEE
calls late, which can fake or hide a result. The script also completes the O3 functional-unit pool,
which otherwise deadlocks on an instruction class no unit accepts.

**The guest's cache geometry.** gem5's device tree has no cache nodes, so the guest has no
`cacheinfo` and tools that read it fall back to defaults. The set-placement receiver takes the L2
geometry from `COVERT_L2_SETS` and `COVERT_L2_WAYS`.

**Replication by varied input.** A restore is deterministic: the same checkpoint with the same script
gives the same run. Samples come from different seeds or inputs, not from repeats.

### Known limits

- No gem5 clusivity gives both an A53's allocation behaviour and its set placement: a real A53 L2 is
  neither inclusive nor exclusive. Set placement is therefore reported as a detection count, not
  scored against the band.
- The LRU policy of the Stock and A76 geometries amplifies eviction-based signals compared with random
  replacement, and gem5 timing has no noise. Channel strength (Cohen's d) read in gem5 is routinely
  above the strongest silicon core.
- MinorCPU does not boot this stack, and the full `xtest` suite does not complete on gem5 in practical
  time; `xtest-min` is the benign workload there.
- The A76 geometry without an L3 fails to load trusted applications; the variant with the L3 is the one
  used.
