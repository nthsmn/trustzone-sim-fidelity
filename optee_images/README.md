# OP-TEE board images

A buildroot external tree (`br2-external/`), a build container (`docker/`) and
helper scripts (`scripts/`) that build, flash and check bootable OP-TEE images
for two boards. Each image boots TF-A, OP-TEE as BL32, U-Boot and Linux, and
contains `tee-supplicant` (started at boot), an OpenSSH server, `xtest`, and
the `optee_example_*` programs with their trusted applications.

| Board | Script name | Build folder | SoC | Boot medium |
| --- | --- | --- | --- | --- |
| NXP i.MX 8M Mini LPDDR4 EVKB (`8MMINILPD4-EVKB`) | `imx8mm` | `8MMINIILPD4-EVKB/` | i.MX8MM (Cortex-A53) | microSD |
| Mixtile Blade 3 (`SBC-Blade3-0432`) | `blade3` | `blade3/` | RK3588 (Cortex-A76 + A55) | eMMC, written over USB |

Relation to the paper: the i.MX8MM measurements were taken on the OP-TEE 4.9
image built by this recipe. The RK3588 measurements were taken on the board's
vendor OP-TEE stack, not on the Blade 3 image built here. See
[../docs/platforms.md](../docs/platforms.md).

These are lab images. Root logs in over SSH with a fixed password (`root` /
`optee`, set in the defconfigs), so do not connect a board to an untrusted
network.

The build folders, the download cache (`.dl/`) and the compiler cache
(`.ccache/`) are several GB each and are not tracked. `scripts/build.sh`
creates them.

## Prerequisites

- Docker and git. All compilation runs in the container.
- `debugfs` (e2fsprogs) for `verify-image.sh`.
- A serial terminal: `tio`, `picocom`, `minicom` or `screen`.
- i.MX8MM: a microSD card and reader.
- Blade 3: `rkdeveloptool` and a USB-C cable to the board's `USB0/ADB` port.
- `net-find-board.sh` needs NetworkManager, `tcpdump` and sudo.

## Build and verify

```sh
cd optee_images
./scripts/build.sh imx8mm            # or: blade3
./scripts/verify-image.sh imx8mm     # also run by build.sh
```

The first run builds the container image and clones buildroot 2026.02.2 into
the build folder. The image is `<build folder>/br-output/images/sdcard.img`
and the log is `<build folder>/build.log`. `JOBS=<n>` sets the make
parallelism.

`verify-image.sh` checks that the bootloader FIT carries a non-empty OP-TEE
payload and that the rootfs has `xtest`, `tee-supplicant`, `sshd` and trusted
applications. A build can succeed without the OP-TEE payload; such an image
boots normally but has no secure world.

To rebuild single components, run make in the container:

```sh
./scripts/dbuild.sh blade3/buildroot bash -c \
  'cd /work/blade3/br-output && make optee-os-dirclean uboot-dirclean && make'
```

Buildroot does not pick up a changed package version or patch until
`<pkg>-dirclean` has been run. Rebuild U-Boot after OP-TEE, because OP-TEE is
packaged inside the U-Boot FIT image.

## i.MX 8M Mini EVKB

Power: 45 W USB-C PD supply on J302. A supply without a 15 V or 20 V profile
lets the board start and then resets it a few seconds into the kernel boot,
after which U-Boot reports `Reset cause: POR`.

Boot switches for microSD (uSDHC2), 1 = ON, 0 = OFF. Use these values rather
than the silkscreen legend, which is wrong on some boards:

```text
SW1101 = 0110110010
SW1102 = 0001101000
```

Flash and open the console:

```sh
./scripts/flash.sh --list                   # identify the card
./scripts/flash.sh imx8mm /dev/sdX          # write and read back
./scripts/console.sh imx8mm /dev/ttyUSB1    # 115200 baud
```

`flash.sh` refuses non-removable disks and asks for confirmation. The factory
image on eMMC is not touched; the boot switches select between the two.

The micro-B debug port J901 creates two ttys. On the tested board the
Cortex-A53 console is the higher-numbered one, contrary to NXP's
getting-started guide. If one is silent, try the other.

SPL, BL31, OP-TEE, U-Boot and the kernel all print on UART2 (`0x30890000`).
The i.MX8M UART addresses are not in numerical order (UART3 is at
`0x30880000`), and a boot stage configured for another UART is silent on the
debug port.

Linux reports `optee: revision 4.9` and a reserved region
`optee_core@be000000`. TF-A (`BL32_BASE`), OP-TEE (`CFG_TZDRAM_START`) and
U-Boot's OP-TEE load address must all use that address.

## Mixtile Blade 3

Power: USB Power Delivery on the `USB1/PD` Type-C port (nearest the board
edge), or 12 V through U.2. A computer USB port is not sufficient: the power
LED and the Ethernet PHY come up but the SoC does not start. `USB0/ADB`
(nearest HDMI) is the data port used for flashing, not a power input.

DIP switch, one position ON at a time:

| Position | 1 | 2 | 3 | 4 | all OFF |
| --- | --- | --- | --- | --- | --- |
| Boot source | eMMC | microSD | SPI flash | MaskROM (USB download) | eMMC, then microSD, then MaskROM |

Flash to eMMC:

```sh
# DIP 4 = ON, USB-C from USB0/ADB to the host, power-cycle
rkdeveloptool ld                     # expect: DevNo=1 ... Maskrom
./scripts/flash-emmc-blade3.sh       # or pass another image as argument
# DIP 1 = ON, power-cycle
```

This overwrites the eMMC, including the vendor image. MaskROM runs from
on-chip ROM and stays available for recovery. The script needs a USB loader
at `blade3/reference/rk3588_spl_loader_v1.18.113.bin`, which is not tracked.
Create it after the first build:

```sh
cd blade3/br-output/build/rockchip-rkbin-*/
./tools/boot_merger RKBOOT/RK3588MINIALL.ini
mkdir -p ../../../reference
cp rk3588_spl_loader_v1.18.113.bin ../../../reference/
```

`flash.sh blade3 /dev/sdX` writes the same image to a microSD card, but the
tested board did not boot from microSD with any image, so eMMC is the
supported path.

Console (`./scripts/console.sh blade3`, 115200 baud): 3-pin debug header,
3.3 V. Pin 1 `UART2_RX_M0_DEBUG` goes to the adapter's TX, pin 2
`UART2_TX_M0_DEBUG` to its RX, pin 3 to ground. Leave any 5 V lead
unconnected. This image sets every boot stage to 115200 baud; vendor and
Armbian images use the RK3588 default of 1500000, which is unreliable over
unshielded flying leads. `scripts/serial-loopback.sh [device] [baud]` tests
an adapter with its TX and RX leads joined.

Network: both RTL8125 ports run a DHCP client. The NICs get a new random MAC
address at every boot, so the DHCP lease, and usually the IP address, changes
with each reboot.

Build notes: mainline U-Boot and Linux have no Blade 3 support, so the board
files are taken from `armbian/build` and kept under
`br2-external/board/mixtile-blade3/`. OP-TEE is pinned to a git commit after
4.9.0 because that release does not boot on this board. The image is built
with `CFG_RK_SECURE_BOOT=n`, `CFG_CORE_ASLR=n` and OP-TEE log level 4.

## Network, SSH and first checks

Both images request a DHCP lease on boot. For a direct cable between host and
board:

```sh
./scripts/net-find-board.sh <host-interface>
```

This puts the host port in NetworkManager shared mode, which runs a DHCP
server on it, and prints the address of each device that appears. Then log in
with `ssh root@<board-ip>` and check the secure world:

```sh
ls /dev/tee*                 # tee0 and teepriv0
dmesg | grep -i optee        # driver and OP-TEE revision
xtest                        # full regression suite
optee_example_hello_world
```

If `/dev/tee0` is missing, look for the OP-TEE banner on the serial console.
A BL32 failure is not visible from Linux.

## Using a board with the benchmark harness

Add a `[setups.<id>]` entry to [../benchmark/setups.toml](../benchmark/setups.toml)
with `engine = "hardware"`, `ssh_host`, `ssh_user`, `ssh_dir` and
`ssh_pass_var`. `ssh_pass_var` names a variable defined in
`benchmark/boards.env` (template: `benchmark/boards.env.example`). The
measurement procedure is in [../docs/reproducing.md](../docs/reproducing.md).

## Pinned versions

| Component | i.MX 8M Mini EVKB | Mixtile Blade 3 |
| --- | --- | --- |
| OP-TEE | 4.9.0, `imx-mx8mmevk` | git `9bcaec96`, `rockchip-rk3588` |
| TF-A | v2.12, `PLAT=imx8mm SPD=opteed` | v2.13.0, `PLAT=rk3588 SPD=opteed` |
| U-Boot | 2025.10 | 2026.07 with Armbian board files |
| Linux | 6.12.16, in-tree `imx8mm-evkb` device tree | 6.12.16 with Armbian device tree |
| Memory init | NXP LPDDR4 training firmware | rkbin DDR blob v1.18 |
| buildroot | 2026.02.2 | 2026.02.2 |

To change an image, edit the board's defconfig (packages, OP-TEE and TF-A make
variables) or `extlinux.conf.in` (kernel command line), or add files under
`board/<board>/rootfs-overlay/`. The Blade 3 defconfig also applies the
patches in `board/mixtile-blade3/patches/<package>/`.
