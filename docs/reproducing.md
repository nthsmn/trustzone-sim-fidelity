# Reproducing the results

There are three levels, from cheap to expensive:

1. regenerate the paper's tables and figures from the stored results (seconds, no simulator);
2. re-run the simulator rows (QEMU: minutes; gem5: hours to days for the full matrix);
3. re-run the silicon rows (needs the boards).

All commands are run from the repository root.

## 1. Tables and figures from the stored results

Needs Python 3.11 or later with `matplotlib` and `numpy` (`pip install -r analysis/requirements.txt`).

```sh
make tables     # Table IV, Table V -> analysis/out/*.tex, also printed as text
make figures    # Fig. 3 (four panels + legend), Fig. 4, Fig. 5 -> analysis/out/*.{pdf,png}
```

Both scripts read `benchmark/results/` and nothing else. The files in `analysis/out/` that ship with
the repository are their output on the published data; [data.md](data.md) describes the data.

## 2. Simulator rows

### Build

Docker is the only host requirement; the toolchains live in the dev container. Expect about 60 GB of
disk for the sources and builds.

```sh
source ./env.sh
make docker-build
make fetch                 # gem5 v25.1.0.1, QEMU v10.1.0, the OP-TEE qemu_v8 tree (pinned manifest)
make qemu gem5 optee       # gem5 is built with the patch in sim_env/configs/gem5/patches/
make covert-build          # workload binaries and trusted applications -> sim_env/build/covert/
make check-hello           # QEMU boots the stack and runs the hello-world TA
```

`make gem5` leaves a copy of the binary in `sim_env/build/gem5-builds/pmufix/`, which is the path the
gem5 setups use.

### QEMU

Nothing else to prepare: the harness adds the workload binaries to the QEMU root filesystem on first
use.

```sh
make bench-run SETUP=qemu-func WORKLOAD=hello-tee
make bench-run SETUP=qemu-a53  WORKLOAD=covert-shmline BENCH_EXTRA='--repeat 3'
```

The two host-load controls of the shared-line experiment (`qemu-a53-hostthrash`, `qemu-a53-hostspin`)
are ordinary `qemu-a53` runs taken while `benchmark/tools/hostload.c` runs on the host: `hostload
thrash 12 64` streams 64 MiB per thread on 12 threads, `hostload spin 12` keeps 12 threads busy without
memory traffic.

### gem5 firmware

gem5 has no platform of its own in TF-A; it is booted as the Arm Foundation FVP
(`VExpress_GEM5_Foundation`), with the Linux image as BL33 and the device tree passed as `HW_CONFIG`.
This firmware is built once, by hand, inside the container (`make shell`), from the OP-TEE tree
fetched above. OP-TEE first, for the FVP flavour of the `vexpress` platform:

```sh
cd /work/sim_env/src/optee/optee_os
make PLATFORM=vexpress-fvp CFG_ARM64_core=y CFG_ARM_GICV3=y \
     CFG_USER_TA_TARGETS=ta_arm64 CROSS_COMPILE64=aarch64-none-linux-gnu-
```

then TF-A, after copying `sim_env/configs/gem5/tfa-optee/gem5-foundation.dts` to
`trusted-firmware-a/fdts/`:

```sh
cd /work/sim_env/src/optee/trusted-firmware-a
OPTEE=../optee_os/out/arm-plat-vexpress/core
make PLAT=fvp CROSS_COMPILE=aarch64-none-linux-gnu- DEBUG=0 LOG_LEVEL=40 \
     FVP_TRUSTED_SRAM_SIZE=256 FVP_USE_GIC_DRIVER=FVP_GICV3 \
     SPD=opteed ARM_TSP_RAM_LOCATION=tdram \
     BL32=$OPTEE/tee-header_v2.bin BL32_EXTRA1=$OPTEE/tee-pager_v2.bin \
     BL32_EXTRA2=$OPTEE/tee-pageable_v2.bin \
     ARM_LINUX_KERNEL_AS_BL33=1 PRELOADED_BL33_BASE=0x80080000 \
     ARM_PRELOADED_DTB_BASE=0x84000000 HW_CONFIG_BASE=0x84000000 \
     FVP_HW_CONFIG_DTS=fdts/gem5-foundation.dts \
     BL33=../linux/arch/arm64/boot/Image MEASURED_BOOT=0 all fip
mkdir -p /work/sim_env/build/gem5-tfa/binaries
cp build/fvp/release/{bl1.bin,fip.bin} /work/sim_env/build/gem5-tfa/binaries/
```

Three of these flags are not optional. `FVP_TRUSTED_SRAM_SIZE=256` matches gem5's 256 KiB trusted SRAM
(BL1 aborts with the 384 KiB default). `HW_CONFIG_BASE=0x84000000` keeps the device tree clear of the
preloaded kernel. `ARM_TSP_RAM_LOCATION=tdram` puts OP-TEE where gem5's trusted DRAM and the FVP
flavour's `CFG_TZDRAM_START` both are.

The root filesystem must be the uncompressed `out-br/images/rootfs.cpio`: under gem5 a gzip-compressed
initramfs was only partly unpacked. The checkpoint flow below builds its own root filesystem from it.
`make check-gem5` (a cold boot with a smoke test) additionally expects
`sim_env/build/gem5-tfa/rootfs-uncomp.cpio`, that cpio with `S99asilomar` appended as
`etc/init.d/S99asilomar`, and a `linux,initrd-end` in the device tree equal to its size; it is not
needed for the paper's rows.

### gem5 checkpoints

A cold boot on a timing CPU takes hours and on O3 is impractical, so every gem5 row restores a
checkpoint taken at the login prompt and receives its workload through `m5 readfile`.

```sh
make gem5-checkpoint-fw    # checkpoint firmware and the two root filesystems
make gem5-checkpoints      # five checkpoints, about 16 min each
```

| checkpoint | cache profile | guest PMU | used by |
| --- | --- | --- | --- |
| `cpt-latest` | Stock | no | `gem5-timing-cpt[-wbclean]`, `gem5-o3-cpt[-wbclean]` |
| `cpt-a53-latest` | A53 | yes | `gem5-timing-cpt-a53`, `gem5-timing-cpt-a53-legacy` |
| `cpt-latest-pmu2` | Stock | yes | `gem5-timing-cpt-pmu2[-wbclean]`, `gem5-o3-cpt-pmu2[-wbclean]` |
| `cpt-a53-latest-pmu2` | A53 | yes | `gem5-timing-cpt-a53-pmu2` |
| `cpt-a76-l3-latest-pmu2` | A76 with L3 | yes | `gem5-o3-cpt-a76[-wbclean]` |

A checkpoint can only be restored into the object graph and root filesystem it was saved with: same
cache profile, same guest-PMU setting, same initramfs. Rebuilding a root filesystem or re-taking a
checkpoint therefore invalidates what was measured on the old one. The writeback setting, the CPU
model (in-order or a switch to O3) and the workload are chosen at restore time.

In a fresh build the two root filesystems hold the same binaries. The published rows were taken while
the workloads were still being added, which is why the first checkpoints lack the PMU node or the
timing TA and a second set (`pmu2`) exists.

### Running

```sh
make bench-list                                                  # setups
make bench-plan                                                  # what a full run would do
make bench-run SETUP=gem5-timing-cpt-a53 WORKLOAD=covert-channel
make bench-suite WORKLOADS=flush-reload,evict-reload SETUPS=gem5-timing-cpt-a53,gem5-o3-cpt-wbclean REPEAT=1
```

Results go to `benchmark/results/bench/<workload>/<setup>/` and overwrite the stored row; set
`BENCH_RESULTS` to write elsewhere. A restored in-order run takes from under a minute to a few minutes
per workload, an O3 run up to about an hour (Spectre v1); full `xtest` does not finish on gem5 and
`xtest-min` stands in for it.

gem5 restores are deterministic. Repeating a run with the same input reproduces it bit for bit and
adds no sample, so replication on gem5 means changing the input: the message seed (`COVERT_SEED`), or
anything that changes the length of the delivered script.

The working-set sweeps of Fig. 3 and the extra runs behind Table IV have their own drivers in
`benchmark/tools/`:

| driver | result folder | content |
| --- | --- | --- |
| `run-a53-ws-sweep.sh` | `sweep-a53-ws/` | A53 geometry, both writebacks |
| `run-stock-ws-sweep.sh` | `sweep-stock-ws/`, `sweep-o3-ws/`, `sweep-a76-ws/` | Stock in-order, Stock O3, A76 O3 (setups and folder given by `SETUPS` and `OUT`) |
| `run-a76-seeds.sh` | `seeds-a76-448/` | A76 pair at 448 KiB, four more seeds |
| `run-covert-set-geomfix.sh` | `covert-set-inputs/geomfix/` | set placement with the L2 geometry passed explicitly |
| `run-blade3-ws-sweep.sh` | `sweep-blade3-ws/` | RK3588 A55 and A76 sweeps (silicon) |
| `rpi3-working-set-sweep.sh` | printed | RPi3 sweep (silicon) |

## 3. Silicon rows

Each board is a setup with `engine = "hardware"` in `benchmark/setups.toml`. The harness reaches it
over SSH from the host (not from the container), copies the static workload binaries and the trusted
applications to it, pipes the workload script to a shell and parses the same markers as on the
simulators.

1. The board must run Linux with OP-TEE, `tee-supplicant`, `xtest` and an SSH server, and accept
   trusted applications signed with the key of the OP-TEE tree built above. `optee_images/` builds such
   an image for the i.MX 8M Mini EVKB and for the Mixtile Blade 3.
2. Copy `benchmark/boards.env.example` to `benchmark/boards.env` and fill in addresses and passwords;
   set `ssh_host` of the setup in `benchmark/setups.toml`.
3. `make covert-build`, then for example:

```sh
make bench-board SETUP=imx8mm-a53 WORKLOAD=covert-channel REPEAT=5
```

The working set, CPU pinning and Spectre parameters of each core are in the setup's `guest_env`. Core
frequency and governor are sampled at the start of each run and stored with it.
