# covert-channel: Prime+Count and the guest binaries

This directory is the Prime+Count workload (`run.sh`, `meta.toml`) and also the
source tree of every guest binary the workloads use: the two trusted
applications and the static normal-world probes. Prime+Count follows Cho et
al., "Prime+Count: Novel Cross-world Covert Channels on ARM TrustZone"
(ACSAC 2018).

## Contents

```text
ta/                    Prime+Count sender TA (9b31f7aa-...)
  prime_count_ta.c       bit 0 reads 64 KiB of the shared buffer, bit 1 reads 1 KiB
ta-timing/             timing TA (7c9d1e55-...), used by tee-timing
src/covert_recv.c      Prime+Count receiver: prime L2, invoke the TA, count L2 refills
src/covert_setrecv.c   set-resolved receiver (covert-set)
src/shmline.c          shared-line receiver (covert-shmline)
src/teetiming.c        secure-world timing probe (tee-timing)
src/flushreload.c      Flush+Reload probe
src/evictreload.c      Evict+Reload probe
src/spectrev1.c        Spectre v1 probe
src/cachecurve.c       memory-hierarchy visibility curve
src/pmustat.c          perf_event_open PMU meter (xtest, xtest-min)
src/pmu_sel.h          per-cluster PMU selection for big.LITTLE
build.sh               builds all of the above
run.sh, meta.toml      the covert-channel workload
```

The receivers and probes talk to OP-TEE through raw `/dev/tee0` ioctls and are
linked statically, so the guest needs neither libteec nor a matching libc.

## Build, stage, run

Builds run inside the dev container.

```sh
# 1. Build the TAs (against the OP-TEE TA dev kit) and the static binaries.
make covert-build                        # output: sim_env/build/covert/

# 2a. QEMU: add them to the rootfs (the harness also does this when needed).
./sim_env/scripts/covert-rootfs.sh qemu  # undo: covert-rootfs.sh restore-qemu

# 2b. gem5: rebuild the checkpoint rootfs, then take the checkpoint again.
make gem5-checkpoint-fw
make gem5-checkpoint

# 3. Run.
make bench-list                          # available setups
make bench-run SETUP=<setup> WORKLOAD=covert-channel
```

The gem5 checkpoint depends on the cache geometry and on whether the guest PMU
is exposed; see [sim_env/README.md](../../sim_env/README.md). Prime+Count's
refill statistic needs the guest PMU. Without it only the probe-time statistic
is reported, and `pmu_available=0`.

## Receiver interfaces

`covert_recv [kib] [bits] [level] [control] [seed]`

- `kib`: primed working set. `run.sh` sets it to the L2 size minus 64 KiB when
  the guest exposes cacheinfo; gem5 guests do not, so gem5 setups pass
  `COVERT_KIB`. The accuracy depends strongly on this value (Fig. 3 of the
  paper sweeps it).
- `level`: 1 = L1D (event 0x03), 2 = L2 (event 0x17, default).
- `control`: 0 = normal, 1 = bit pinned to 0, 2 = no invoke, 3 = bit pinned
  to 1. Controls 1 and 2 are used by the `covert-oracle` workload.
- Output: refill and probe-time statistics per bit class, then `COVERT
  key=value` lines with Cohen's d, the held-out accuracy and the learned decode
  polarity for both statistics.

`covert_setrecv [trials] [depth] [bit] [offA] [offB] [arena_mb]`

- Invokes the same TA command at memref offsets `offA` and `offB` and images
  L2 refills per set (page group x 64 line offsets). `follow_delta` is the
  contrast between the two offsets' windows in the best page group, `follow_z`
  its z-score against the other groups, and `global_sd` the per-set noise
  floor.
- Needs `/proc/self/pagemap` and the guest PMU. The L2 geometry comes from
  sysfs cacheinfo; on gem5, pass `COVERT_L2_SETS` and `COVERT_L2_WAYS` to
  `covert-set/run.sh`.

The other probes document their arguments and environment variables in the
header of their source file.
