# Workloads

A workload is a guest-side test that the benchmark harness
(`benchmark/bench.py`) runs unchanged on every setup in
`benchmark/setups.toml`: QEMU, gem5 and the hardware boards. The guest software
(TF-A, OP-TEE, Linux, rootfs) is the same everywhere, so one script exercises
the TEE the same way on each platform and only the platform under it changes.

## Contract

Each `workloads/<name>/` directory holds:

- `run.sh`, the guest-side script. It runs as root in the normal-world shell
  after boot and must
  - be POSIX sh (BusyBox), with no bashisms,
  - start `tee-supplicant` if it invokes a TA,
  - print `ASILOMAR-BEGIN <name>` before its work and
    `ASILOMAR-END <name> rc=<code>` after it.
- `meta.toml`, which declares `description`, `timeout` (seconds), `needs_tee`,
  and a list of `[[metrics]]` (a `name`, a `regex` applied to the console
  output between the two markers, and the capture `group`). Optional flags
  restrict where the workload runs: `requires_guest_bin` (needs binaries staged
  in the rootfs), `requires_guest_pmu`, `engines`, and `heavy` (skipped unless
  `--include-heavy` is given).

A run succeeds when the harness sees `ASILOMAR-END <name> rc=0` on the
normal-world console. Parameters reach `run.sh` as environment variables, set
per setup (`guest_env` in `setups.toml`) or per run (`--guest-env K=V`).

Adding a workload means adding a directory here; the launch logic does not
change.

## Gates

Each side-channel workload reports, in the same run, a gate that says whether
the mechanism it relies on was exercised on that platform (Table III of the
paper). A result is read only if its gate passes; a failed gate means the
question could not be asked there, not that the channel is absent.

## Workloads

| Workload | What it runs | Gate | TEE |
| --- | --- | --- | --- |
| `covert-channel` | Prime+Count: the receiver primes an L2-sized working set, invokes the sender TA and recovers each bit from L2 refills | PMU live (`pmu_available`) | yes |
| `covert-set` | Set placement: the same TA command at two memref offsets, L2 refills imaged per set | PMU live (`setresolved=ok`) | yes |
| `covert-shmline` | Shared line: Evict+Reload on a line of the shared memref that the TA reads or not | control arms (`ctrl_outside_acc`, `ctrl_noinvoke_acc`) near 50 % | yes |
| `flush-reload` | Flush+Reload on one set of lines, with `DC CIVAC` | `flush_works` | no |
| `evict-reload` | The same probe with capacity eviction in place of the flush | `evict_works` | no |
| `tee-timing` | Timing of a non-constant-time comparison inside a TA (positive control) | live clock (`tee_time_works`) | yes |
| `spectre-v1` | Spectre v1 bounds-check bypass within one process | live readout (`readout_works`, with `evict_mode`) | no |
| `cache-curve` | Pointer-chase working-set sweep: can the guest see the cache hierarchy | dynamic range (`dense_hierarchy_visible`) | no |
| `xtest-min` | Fixed subset of the OP-TEE regression suite under the PMU meter | subtests pass (`xtest_failed` = 0) | yes |
| `xtest` | Full OP-TEE regression suite under the PMU meter (`heavy`) | subtests pass (`xtest_failed` = 0) | yes |
| `hello-tee` | Smoke test: hello-world TA, then `xtest 1001 1004` | | yes |
| `covert-oracle` | gem5 only: Prime+Count conditions bracketed by gem5 statistics dumps, to read L2 occupancy out of band | | yes |

The sources of the probes and the two TAs are in `covert-channel/`; see
[covert-channel/README.md](covert-channel/README.md). The choice of tests in
`xtest-min` is explained in [xtest-min/README.md](xtest-min/README.md).

## Guest binaries

Except for `hello-tee`, the workloads need binaries that the harness does not
deliver with `run.sh`: the static probes and `pmustat` in `/usr/bin`, and the
two TAs in `/lib/optee_armtz`. Build them once with `make covert-build`
(`covert-channel/build.sh`, output in `sim_env/build/covert/`). They are then
staged per engine:

- QEMU: `sim_env/scripts/covert-rootfs.sh qemu` adds them to the rootfs; the
  harness runs it when needed.
- gem5: `make gem5-checkpoint-fw` puts them in the checkpoint rootfs, and the
  checkpoint has to be taken again (`make gem5-checkpoints`).
- Hardware: the harness copies them to the board over SSH before the run.

`xtest` itself is part of the stock rootfs; only `pmustat` is added.

## Delivery of `run.sh`

- QEMU: `benchmark/drive-guest.exp` types the script into the guest console
  after login.
- gem5, cold boot: the script is placed in the initramfs as an init hook.
- gem5, checkpoint restore: the guest fetches the script from the host with
  `m5 readfile`, so one checkpoint serves every workload.
- Hardware: the script is piped to `sh -s` on the board over SSH and the same
  markers are parsed from its output. Credentials come from
  `benchmark/boards.env` (template: `benchmark/boards.env.example`). These
  runs start from the host, not from the dev container.

See [docs/reproducing.md](../docs/reproducing.md) for the full procedure and
[docs/platforms.md](../docs/platforms.md) for the platforms.
