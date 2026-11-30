# sim_env

Everything needed to build gem5 and QEMU and to boot the TrustZone stack (TF-A, OP-TEE, Linux,
buildroot) on them. The workloads are in [`../workloads/`](../workloads/), the harness that launches
them in [`../benchmark/`](../benchmark/).

```text
sim_env/
├── docker/                 dev container (toolchains for gem5, QEMU, OP-TEE)
├── scripts/                fetch, build, check and checkpoint helpers; run inside the container
├── configs/
│   ├── optee-manifest.xml  pinned revisions of the OP-TEE qemu_v8 tree
│   └── gem5/
│       ├── tfa-optee/      cold-boot configuration, device tree, smoke-test init script
│       ├── checkpoint/     checkpoint/restore configuration (all cache profiles), device tree, init script
│       └── patches/        patches applied to gem5 before building
├── src/                    third-party sources (not tracked)
└── build/                  build outputs (not tracked)
    ├── qemu/               QEMU build and install prefix
    ├── gem5-builds/        gem5 binaries pinned by the setups
    ├── gem5-tfa/           TF-A firmware for gem5
    ├── gem5-cpt/           checkpoint firmware, root filesystems and checkpoints
    └── covert/             static aarch64 workload binaries and trusted applications
```

Versions are pinned in [`../env.sh`](../env.sh): gem5 v25.1.0.1, QEMU v10.1.0, and the OP-TEE tree
through the manifest snapshot (OP-TEE 4.10, TF-A v2.14, Linux 6.18).

The build sequence, the gem5 firmware and the checkpoints are described in
[`../docs/reproducing.md`](../docs/reproducing.md); the gem5 cache profiles and what makes a
configuration valid in [`../docs/platforms.md`](../docs/platforms.md).

Notes:

- Run the commands from the repository root; `make shell` opens the container at `/work`.
- A gem5 binary that produced results is kept under `build/gem5-builds/<name>/` and named by the
  setups, so rebuilding the source tree does not change it.
- `make shell` and `make run-optee` publish the debug ports on localhost: QEMU gdbstub 1234, gem5
  remote GDB 7000 (+ cpu id), gem5 terminal 3456, guest SSH 5522.
