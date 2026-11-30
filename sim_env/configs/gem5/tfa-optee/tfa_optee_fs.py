# Boot TF-A v2.14 (EL3) + OP-TEE 4.10 (S-EL1) + Linux 6.18 + buildroot
# userspace on gem5 v25.1.0.1, VExpress_GEM5_Foundation. Run through
# scripts/check-gem5.sh.
#
# Wraps gem5's configs/example/arm/baremetal.py and its ArmTrustedFirmware
# workload, which loads from $M5_PATH/binaries:
#   bl1.bin @ 0x00000000   Trusted ROM  (gem5 "bootmem")
#   fip.bin @ 0x08000000   NOR FLASH0   (gem5 "flash0")
# and adds the TF-A preloaded-kernel convention of the Foundation FVP:
#   Image           @ 0x80080000  (TF-A PRELOADED_BL33_BASE)
#   rootfs cpio     @ 0x88000000  (linux,initrd-start in the DTB)
# The DTB is not loaded here: it is built into the FIP as TF-A's HW_CONFIG
# (FVP_HW_CONFIG_DTS=fdts/gem5-foundation.dts, HW_CONFIG_BASE=0x84000000) and
# passed to the kernel in x0 by BL31.
#
# TF-A build (PLAT=fvp) matching this script:
#   make PLAT=fvp CROSS_COMPILE=aarch64-none-linux-gnu- DEBUG=0 LOG_LEVEL=40 \
#     FVP_TRUSTED_SRAM_SIZE=256 FVP_USE_GIC_DRIVER=FVP_GICV3 \
#     SPD=opteed ARM_TSP_RAM_LOCATION=tdram \
#     BL32=<optee>/core/tee-header_v2.bin \
#     BL32_EXTRA1=<optee>/core/tee-pager_v2.bin \
#     BL32_EXTRA2=<optee>/core/tee-pageable_v2.bin \
#     ARM_LINUX_KERNEL_AS_BL33=1 PRELOADED_BL33_BASE=0x80080000 \
#     ARM_PRELOADED_DTB_BASE=0x84000000 HW_CONFIG_BASE=0x84000000 \
#     FVP_HW_CONFIG_DTS=fdts/gem5-foundation.dts \
#     BL33=<linux>/arch/arm64/boot/Image MEASURED_BOOT=0 all fip
# OP-TEE OS build:
#   make PLATFORM=vexpress-fvp CFG_ARM64_core=y CFG_ARM_GICV3=y \
#     CROSS_COMPILE64=aarch64-none-linux-gnu- CFG_USER_TA_TARGETS=ta_arm64 \
#     CROSS_COMPILE_ta_arm64=aarch64-none-linux-gnu- all
#
# Consoles: m5out/system.terminal = UART0 (TF-A + Linux),
#           m5out/system.realview.uart1.device = UART1 (OP-TEE).
#
# The initramfs must be an uncompressed cpio: with rootfs.cpio.gz the kernel
# drops part of the archive when unpacking on gem5.
import os
import sys

# Default to paths derived from this file's location (sim_env/configs/gem5/
# tfa-optee/ -> sim_env/). GEM5_DIR and OPTEE_DIR override them.
_SIM_ENV = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
GEM5_DIR = os.environ.get("GEM5_DIR", os.path.join(_SIM_ENV, "src", "gem5"))
OPTEE_DIR = os.environ.get("OPTEE_DIR", os.path.join(_SIM_ENV, "src", "optee"))

sys.path.insert(0, os.path.join(GEM5_DIR, "configs"))
sys.path.insert(0, os.path.join(GEM5_DIR, "configs/example/arm"))

import workloads

KERNEL = os.environ.get(
    "TFA_KERNEL", os.path.join(OPTEE_DIR, "linux/arch/arm64/boot/Image")
)
# Uncompressed cpio (optionally with an overlay cpio concatenated).
INITRD = os.environ.get(
    "TFA_INITRD", os.path.join(OPTEE_DIR, "out-br/images/rootfs.cpio")
)
KERNEL_ADDR = 0x80080000  # TF-A PRELOADED_BL33_BASE
INITRD_ADDR = 0x88000000  # linux,initrd-start in gem5-foundation.dts

_orig_init = workloads.ArmTrustedFirmware.__init__


def _patched_init(self, obj, system, **kwargs):
    _orig_init(self, obj, system, **kwargs)
    self.extras = list(self.extras) + [KERNEL, INITRD]
    self.extras_addrs = list(self.extras_addrs) + [KERNEL_ADDR, INITRD_ADDR]


workloads.ArmTrustedFirmware.__init__ = _patched_init

import baremetal

# gem5 (<= v25.1) advertises FEAT_PMULL in the ID registers but does not
# implement the 64-bit polynomial multiply (src/arch/arm/isa/insts/neon64.isa).
# Linux >= 6.14 uses it in crc32 when advertised and takes an Undefined
# Instruction exception that kills init. Remove FEAT_PMULL from the CPU release
# so the kernel uses its generic fallback.
from m5.objects import ArmDefaultRelease, ArmExtension

_orig_create = baremetal.create


def _patched_create(args):
    system = _orig_create(args)
    release = ArmDefaultRelease()
    release.remove(ArmExtension("FEAT_PMULL"))
    system.release = release
    return system


baremetal.create = _patched_create

baremetal.main()
