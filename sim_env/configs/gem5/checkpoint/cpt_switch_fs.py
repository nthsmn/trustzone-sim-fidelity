# gem5 full-system config for checkpoint and restore with an optional CPU
# switch. All checkpoint-based gem5 setups use it.
#
# gem5 must restore a checkpoint under the system configuration it was saved
# with, and booting this stack on the O3 model is impractically slow. The
# config therefore instantiates two CPU clusters in every invocation: the
# TimingSimpleCPU cores, which boot the guest and own the caches, and O3 cores
# that start switched out. The object graph is the same at creation and at
# restore; a restore with --switch-o3 then moves execution onto the O3 cores
# with m5.switchCpus(). TimingSimpleCPU is used for boot because it is a
# timing-mode model, so the caches exist, and is much faster than O3.
#
#   create : ... --checkpoint
#   restore: ... --restore <dir> --readfile <workload> [--switch-o3]
#
# The cache profile, the guest PMU setting and the initramfs must be the same
# at restore as at creation. Parameter overrides (replacement policy,
# clusivity, writeback_clean, latencies) can be applied at restore.
import argparse
import os
import sys

import m5
from m5.objects import (
    ArmDefaultRelease,
    ArmExtension,
    LRURP,
    RandomRP,
    Root,
    TimingSimpleCPU,
    TreePLRURP,
)

# Cache profile, selected with GEM5_CACHE_PROFILE. It is applied to the boot
# cluster's caches, which the O3 cores adopt on switchCpus(), so it holds for
# both CPU models.
#   default : gem5's Arm example caches: L1D 32KiB/2-way, L2 1MiB/16-way LRU
#             mostly_excl, L1D writeback_clean=False. _validate_cache_config
#             rejects this pairing unless GEM5_L1D_WB_CLEAN=1 repairs it or
#             GEM5_ALLOW_BROKEN_CACHE=1 accepts it.
#   a53     : Cortex-A53: L1D 32KiB/4-way, L2 512KiB/16-way mostly_excl,
#             random replacement, L1D writeback_clean=True.
#   a76, a76-l3, a76-l3-default : Cortex-A76, described below.
CACHE_PROFILE = os.environ.get("GEM5_CACHE_PROFILE", "default")

# GEM5_WITH_PMU=1 exposes a guest-visible PMU. gem5's ArmPMU maps
# L1D_CACHE_REFILL (0x03) and L2D_CACHE_REFILL (0x17) to the cache fill probe
# points, so the guest can count refills with perf_event_open. INTID 23
# (DT PPI 7) matches the pmu node in gem5-foundation-cpt.dts. The PMU is part
# of the object graph: a checkpoint saved without it restores only without it,
# and one saved with it only with it.
WITH_PMU = os.environ.get("GEM5_WITH_PMU", "0") == "1"
# GEM5_O3_PMU (default 1; effective only with GEM5_WITH_PMU=1 and --switch-o3)
# gives each O3 core its own ArmPMU. Without it the O3 ISA keeps gem5's dummy
# PMU device, which ignores the guest's writes, and the counters are unusable
# after the switch. The PMU is per core because ArmPMU keeps a pointer to the
# last ISA it was constructed for, so one shared with the boot core would read
# the wrong registers. The O3 PMUs have no checkpoint section and start reset;
# the workload programs them after the switch.
O3_PMU = os.environ.get("GEM5_O3_PMU", "1") == "1"
PMU_PPI = 23

# GEM5_L2_RP overrides the L2 replacement policy after the profile is applied,
# leaving size, associativity and clusivity unchanged. The policy object is
# rebuilt in create(), so the override can be set at restore.
L2_RP = os.environ.get("GEM5_L2_RP", "").lower()
_L2_RP_CLASSES = {"lru": LRURP, "random": RandomRP, "treeplru": TreePLRURP}

# GEM5_L2_CLUSIVITY overrides the L2 clusivity after the profile is applied.
# It is a parameter, not graph structure, so it can also be set at restore.
L2_CLUSIVITY = os.environ.get("GEM5_L2_CLUSIVITY", "").lower()
_L2_CLUSIVITY_VALUES = ("mostly_incl", "mostly_excl")


# Cortex-A76 profiles on gem5's generic O3 core. Geometry and clusivity follow
# the A76 and DSU technical reference manuals; latencies, pipeline and clock
# keep the gem5 defaults, so only the caches differ from the default profile.
#   a76            : L1I/L1D 64KiB/4-way TreePLRU, L2 512KiB/8-way mostly_incl.
#                    The A76 L2 is strictly inclusive of the L1D; mostly_incl
#                    is the closest gem5 offers (no back-invalidation). No L3.
#   a76-l3         : a76 plus a shared 3MiB/12-way mostly_excl L3, with L2
#                    writeback_clean=True so that clean L2 victims fill the L3
#                    (as on the A76: CPUECTLR.CA_UCLEAN_EVICT_EN resets to 1).
#   a76-l3-default : a76-l3 with L2 writeback_clean=False. The L3 then never
#                    fills from clean L2 victims. _validate_cache_config
#                    rejects it unless GEM5_ALLOW_BROKEN_CACHE=1.
# The L1D keeps writeback_clean=False, which is valid in front of a mostly_incl
# L2, so for the A76 profiles the writeback_clean choice sits between L2 and L3.
_A76_PROFILES = ("a76", "a76-l3", "a76-l3-default")


def _profile_has_l3(profile=None):
    return (profile if profile is not None else CACHE_PROFILE) in (
        "a76-l3", "a76-l3-default")


def _last_cache_level():
    # Only the a76-l3 profiles add a cache level.
    return 3 if _profile_has_l3() else 2


def _apply_a76_profile(system):
    bc = system.cpu_cluster[0]
    # L1I + L1D: 64 KiB, 4-way, pseudo-LRU -> TreePLRURP (closest gem5 offers).
    for cpu in bc.cpus:
        cpu.dcache.size = "64KiB"
        cpu.dcache.assoc = 4
        cpu.dcache.replacement_policy = TreePLRURP()
        # writeback_clean=False is the valid setting in front of a mostly_incl
        # L2.
        cpu.dcache.writeback_clean = False
        cpu.icache.size = "64KiB"
        cpu.icache.assoc = 4
        cpu.icache.replacement_policy = TreePLRURP()
    # L2: 512 KiB, 8-way. The TRM does not define its replacement policy, so
    # gem5's default (LRU) is kept.
    bc.l2.size = "512KiB"
    bc.l2.assoc = 8
    bc.l2.clusivity = "mostly_incl"
    if _profile_has_l3():
        # Shared L3: 3 MiB, 12-way, mostly_excl (the DSU allocates single-core
        # private data exclusively). Replacement policy: gem5 default (LRU).
        system.l3.size = "3MiB"
        system.l3.assoc = 12
        system.l3.clusivity = "mostly_excl"
        # A mostly_excl L3 fills from read-only data only if the L2 writes
        # back its clean victims: a76-l3 enables that, a76-l3-default does not.
        bc.l2.writeback_clean = (CACHE_PROFILE == "a76-l3")
        print(f">> a76 profile: L1 64KiB/4w TreePLRU, L2 512KiB/8w mostly_incl, "
              f"L3 3MiB/12w mostly_excl, L2 writeback_clean="
              f"{bool(bc.l2.writeback_clean)}")
    else:
        print(">> a76 profile: L1 64KiB/4w TreePLRU, L2 512KiB/8w mostly_incl, "
              "no L3")


def _apply_cache_profile(system):
    if CACHE_PROFILE in _A76_PROFILES:
        _apply_a76_profile(system)
        return
    if CACHE_PROFILE != "a53":
        # Default profile: gem5's Arm example caches pair a mostly_excl L2
        # with L1D writeback_clean=False. GEM5_L1D_WB_CLEAN=1 sets it to True;
        # otherwise the pairing is kept and _validate_cache_config requires
        # GEM5_ALLOW_BROKEN_CACHE=1.
        if os.environ.get("GEM5_L1D_WB_CLEAN") == "1":
            for cpu in system.cpu_cluster[0].cpus:
                cpu.dcache.writeback_clean = True
        return
    bc = system.cpu_cluster[0]
    bc.l2.size = "512KiB"
    bc.l2.assoc = 16
    bc.l2.replacement_policy = RandomRP()
    bc.l2.clusivity = "mostly_excl"
    for cpu in bc.cpus:
        cpu.dcache.size = "32KiB"
        cpu.dcache.assoc = 4
        cpu.dcache.replacement_policy = RandomRP()
        # The A53 L2 is exclusive on the data side: per the TRM, data is
        # allocated to the L2 only when evicted from the L1. A mostly_excl L2
        # must therefore receive the L1D's clean victims as well as its dirty
        # ones; otherwise clean victims are dropped and read-only data never
        # occupies the L2 (see writeback_clean in gem5's src/mem/cache/Cache.py).
        # GEM5_L1D_WB_CLEAN=0 leaves it False, to measure gem5's default
        # pairing.
        if os.environ.get("GEM5_L1D_WB_CLEAN", "1") == "1":
            cpu.dcache.writeback_clean = True


# GEM5_CACHE_LAT=a53 replaces gem5's default tag/data/response latencies
# (L1D 2/2/1, L2 12/12/5) with values closer to a Cortex-A53. Latencies are
# parameters, so this can be applied at restore.
CACHE_LAT = os.environ.get("GEM5_CACHE_LAT", "").lower()

_CACHE_LAT_PROFILES = {
    "a53": {"l1d": (1, 1, 1), "l2": (6, 6, 2)},
}


def _apply_cache_lat(system):
    if not CACHE_LAT:
        return
    if CACHE_LAT not in _CACHE_LAT_PROFILES:
        raise ValueError(f"GEM5_CACHE_LAT={CACHE_LAT!r} not in "
                         f"{sorted(_CACHE_LAT_PROFILES)}")
    prof = _CACHE_LAT_PROFILES[CACHE_LAT]
    bc = system.cpu_cluster[0]
    bc.l2.tag_latency, bc.l2.data_latency, bc.l2.response_latency = prof["l2"]
    for cpu in bc.cpus:
        (cpu.dcache.tag_latency, cpu.dcache.data_latency,
         cpu.dcache.response_latency) = prof["l1d"]
    print(f">> cache latency calibration: {CACHE_LAT} "
          f"(L1D {prof['l1d']}, L2 {prof['l2']})")


# GEM5_PREFETCH=stride adds an L2 stride prefetcher; the caches have none by
# default. This adds a SimObject that the checkpoint does not contain.
PREFETCH = os.environ.get("GEM5_PREFETCH", "").lower()


def _apply_prefetch(system):
    if not PREFETCH:
        return
    if PREFETCH != "stride":
        raise ValueError(f"GEM5_PREFETCH={PREFETCH!r} not in ['stride']")
    from m5.objects import StridePrefetcher
    bc = system.cpu_cluster[0]
    bc.l2.prefetcher = StridePrefetcher(clk_domain=bc.l2.clk_domain)
    print(">> L2 stride prefetcher enabled")


def _apply_l2_rp(system):
    if not L2_RP:
        return
    if L2_RP not in _L2_RP_CLASSES:
        raise ValueError(f"GEM5_L2_RP={L2_RP!r} not in {sorted(_L2_RP_CLASSES)}")
    system.cpu_cluster[0].l2.replacement_policy = _L2_RP_CLASSES[L2_RP]()


def _apply_l2_clusivity(system):
    if not L2_CLUSIVITY:
        return
    if L2_CLUSIVITY not in _L2_CLUSIVITY_VALUES:
        raise ValueError(f"GEM5_L2_CLUSIVITY={L2_CLUSIVITY!r} not in "
                         f"{sorted(_L2_CLUSIVITY_VALUES)}")
    system.cpu_cluster[0].l2.clusivity = L2_CLUSIVITY
    print(f">> L2 clusivity override: {L2_CLUSIVITY}")


def _validate_cache_config(system):
    """Reject a cache hierarchy that cannot hold a read-only footprint.

    A mostly-exclusive cache does not allocate on a demand fill; it fills only
    from the victims of the cache above it. If that cache has
    writeback_clean=False, its clean victims are dropped and read-only data
    never occupies the exclusive level. Cache channels that rely on occupancy
    or line residency then carry no signal, while the system still boots and
    runs. gem5 documents the constraint (src/mem/cache/Cache.py) but does not
    enforce it.

    GEM5_ALLOW_BROKEN_CACHE=1 turns the error into a warning, for setups that
    measure gem5's default pairing.
    """
    cluster = system.cpu_cluster[0]
    allow = os.environ.get("GEM5_ALLOW_BROKEN_CACHE", "0") == "1"

    # Check 1: mostly_excl L2 behind an L1D with writeback_clean=False (default
    # and a53 profiles).
    if str(cluster.l2.clusivity) == "mostly_excl":
        offenders = [cpu for cpu in cluster.cpus
                     if not bool(cpu.dcache.writeback_clean)]
        if offenders:
            msg = (f"cache config is INVALID: l2.clusivity=mostly_excl with "
                   f"writeback_clean=False on {len(offenders)} L1D cache(s). "
                   f"A read-only footprint can then never occupy the L2, so "
                   f"occupancy and single-line-residency cache channels read "
                   f"chance for a reason that has nothing to do with the guest. "
                   f"Fix: set writeback_clean=True on the L1Ds (the A53's L2 is "
                   f"a data-side victim cache, so mostly_excl is correct and "
                   f"should stay). See docs/platforms.md.")
            if allow:
                print(f">> !! WARNING (GEM5_ALLOW_BROKEN_CACHE=1): {msg}")
            else:
                raise ValueError(msg)

    # Check 2: the same constraint one level down, a mostly_excl L3 behind an L2
    # with writeback_clean=False. Skipped when there is no L3.
    l3 = getattr(system, "l3", None)
    if l3 is not None and str(l3.clusivity) == "mostly_excl" \
            and not bool(cluster.l2.writeback_clean):
        msg = ("cache config is INVALID: l3.clusivity=mostly_excl with L2 "
               "writeback_clean=False. Clean L2 victims are dropped, so the L3 "
               "never fills from a read-only footprint -- the same defect as "
               "check 1, one level down. Fix: set writeback_clean=True on the "
               "L2 (the DSU L3 is a victim cache; the A76 writes UniqueClean "
               "evictions to it, CPUECTLR.CA_UCLEAN_EVICT_EN=1). See "
               "docs/reproducing.md.")
        if allow:
            print(f">> !! WARNING (GEM5_ALLOW_BROKEN_CACHE=1): {msg}")
        else:
            raise ValueError(msg)

# Default to paths derived from this file's location (sim_env/configs/gem5/
# checkpoint/ -> sim_env/). GEM5_DIR and OPTEE_DIR override them.
_SIM_ENV = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
GEM5_DIR = os.environ.get("GEM5_DIR", os.path.join(_SIM_ENV, "src", "gem5"))
OPTEE_DIR = os.environ.get("OPTEE_DIR", os.path.join(_SIM_ENV, "src", "optee"))

sys.path.insert(0, os.path.join(GEM5_DIR, "configs"))
sys.path.insert(0, os.path.join(GEM5_DIR, "configs/example/arm"))

import devices  # noqa: E402
import workloads  # noqa: E402
from common import MemConfig, ObjectList  # noqa: E402
from common.cores.arm import O3_ARM_v7a  # noqa: E402

KERNEL = os.environ.get(
    "TFA_KERNEL", os.path.join(OPTEE_DIR, "linux/arch/arm64/boot/Image")
)
INITRD = os.environ["TFA_INITRD"]
KERNEL_ADDR = 0x80080000  # TF-A PRELOADED_BL33_BASE
INITRD_ADDR = 0x88000000  # linux,initrd-start in the 96 MiB-window DTB

_orig_init = workloads.ArmTrustedFirmware.__init__


def _patched_init(self, obj, system, **kwargs):
    _orig_init(self, obj, system, **kwargs)
    self.extras = list(self.extras) + [KERNEL, INITRD]
    self.extras_addrs = list(self.extras_addrs) + [KERNEL_ADDR, INITRD_ADDR]


workloads.ArmTrustedFirmware.__init__ = _patched_init


def create(args):
    platform = ObjectList.platform_list.get(args.machine_type)
    # Timing memory mode in every invocation, so the caches always exist and
    # the configuration is the same at creation and at restore.
    system = devices.SimpleSystem(
        True,  # want_caches
        args.mem_size,
        platform=platform(),
        mem_mode="timing",
        readfile=args.readfile,
    )
    MemConfig.config_mem(args, system)

    # gem5 advertises FEAT_PMULL but does not implement 64-bit PMULL, which
    # Linux >= 6.14 uses in crc32 when advertised.
    release = ArmDefaultRelease()
    release.remove(ArmExtension("FEAT_PMULL"))
    system.release = release

    system.workload = workloads.workload_list.get(args.workload)("", system)

    # Wire up the memory system before adding clusters (as baremetal.py does).
    system.connect()

    # Boot cores and the O3 cores switched to on restore. Both clusters exist
    # in every invocation.
    system.cpu_cluster = [
        devices.ArmCpuCluster(
            system, args.num_cores, args.cpu_freq, "1.0V",
            TimingSimpleCPU, devices.L1I, devices.L1D, devices.L2,
        ),
        devices.ArmCpuCluster(
            system, args.num_cores, args.cpu_freq, "1.0V",
            O3_ARM_v7a.O3_ARM_v7a_3,
            O3_ARM_v7a.O3_ARM_v7a_ICache,
            O3_ARM_v7a.O3_ARM_v7a_DCache,
            O3_ARM_v7a.O3_ARM_v7aL2,
        ),
    ]
    # The O3 cores start switched out. m5.switchCpus() requires each O3 core to
    # have the cpu_id of the core it replaces, but CpuCluster numbers CPUs from
    # a global counter, so renumber the O3 cores.
    for boot_cpu, o3_cpu in zip(system.cpu_cluster[0].cpus,
                                system.cpu_cluster[1].cpus):
        o3_cpu.cpu_id = boot_cpu.cpu_id
        # socket_id must match as well. MPIDR.Aff1 is derived from it and the
        # guest addresses SGIs to the affinity it read at boot, so with the
        # second cluster's socket id (1) interrupts between cores are lost
        # after the CPU switch.
        o3_cpu.socket_id = boot_cpu.socket_id
        o3_cpu.switched_out = True

    # Only the boot cluster gets caches. On switchCpus() the O3 cores adopt the
    # boot cores' port connections, which requires their own ports to be
    # unconnected. SimpleSystem.addCaches() covers every registered cluster,
    # so restrict it to the boot cluster.
    all_clusters = system._clusters
    system._clusters = [all_clusters[0]]
    system.addCaches(True, last_cache_level=_last_cache_level())
    system._clusters = all_clusters

    # Apply the selected profile and overrides. Parameters are read at
    # m5.instantiate(), which runs after create() returns.
    _apply_cache_profile(system)
    _apply_l2_rp(system)
    _apply_l2_clusivity(system)
    _validate_cache_config(system)
    _apply_cache_lat(system)
    _apply_prefetch(system)
    print(f">> cache profile: {CACHE_PROFILE} "
          f"(L2 {system.cpu_cluster[0].l2.size}, assoc {system.cpu_cluster[0].l2.assoc})"
          + (f", L2 rp override: {L2_RP}" if L2_RP else "")
          + (f", L2 clusivity override: {L2_CLUSIVITY}" if L2_CLUSIVITY else "")
          + (", L1D writeback_clean=True"
             if all(bool(cpu.dcache.writeback_clean)
                    for cpu in system.cpu_cluster[0].cpus)
             else ", L1D writeback_clean=False (shipped pairing / LEGACY)"))

    # Guest PMU on the boot cluster. Must run after addCaches, because the
    # refill events attach to the L1D and L2 fill probes.
    if WITH_PMU:
        bc = system.cpu_cluster[0]
        bc.addPMUs([PMU_PPI] * len(bc.cpus))
        print(f">> PMU wired on boot cluster (INTID {PMU_PPI} = DT PPI 7)")
    if WITH_PMU and O3_PMU and args.switch_o3:
        _wire_o3_pmus(system)
    return system


def _wire_o3_pmus(system):
    """Give each O3 core its own ArmPMU. Cache events attach to the boot
    cluster's L1D and L2, which the O3 cores adopt on switchCpus(); CPU and
    TLB events attach to the O3 core itself."""
    from m5.objects import ArmPMU, ArmPPI
    boot, o3 = system.cpu_cluster[0], system.cpu_cluster[1]
    for bcpu, ocpu in zip(boot.cpus, o3.cpus):
        for isa in ocpu.isa:
            isa.pmu = ArmPMU(interrupt=ArmPPI(num=PMU_PPI))
            isa.pmu.addArchEvents(
                cpu=ocpu, itb=ocpu.mmu.itb, dtb=ocpu.mmu.dtb,
                l2_shared=ocpu.mmu.l2_shared,
                icache=bcpu.icache, dcache=bcpu.dcache, l2cache=boot.l2)
    print(f">> PMU wired on O3 cluster too (INTID {PMU_PPI}); cache events from the boot caches")


def run(args, system):
    while True:
        event = m5.simulate()
        cause = event.getCause()
        if cause == "checkpoint":
            cpt = os.path.join(m5.options.outdir, "cpt.%d" % m5.curTick())
            print(f"Dropping checkpoint at tick {m5.curTick()}")
            m5.checkpoint(cpt)
            print("Checkpoint done.")
        else:
            print(f"{cause} ({event.getCode()}) @ {m5.curTick()}")
            break


# gem5's DefaultFUPool has no functional unit for the OpClasses below, which
# include the Armv8 crypto and CRC groups and NEON EXT. An O3 instruction whose
# OpClass has no functional unit can never leave the instruction queue and
# stalls its core permanently. memcpy and OP-TEE's crypto code execute such
# instructions, so the O3 cluster gets a completed pool.
_O3_MISSING_OPCLASSES = [
    # The OpClass values of src/cpu/FuncUnit.py that DefaultFUPool does not
    # cover.
    "SimdDiv", "SimdReduceAdd", "SimdReduceAlu", "SimdReduceCmp",
    "SimdFloatReduceAdd", "SimdFloatReduceCmp", "SimdAes", "SimdAesMix",
    "SimdSha1Hash", "SimdSha1Hash2", "SimdSha256Hash", "SimdSha256Hash2",
    "SimdShaSigma2", "SimdShaSigma3", "SimdSha3", "SimdSm4e", "SimdCrc",
    "SimdPredAlu", "SimdDotProd", "Matrix", "MatrixMov", "MatrixOP",
    "InstPrefetch", "SimdUnitStrideLoad", "SimdUnitStrideStore",
    "SimdUnitStrideMaskLoad", "SimdUnitStrideMaskStore", "SimdStridedLoad",
    "SimdStridedStore", "SimdIndexedLoad", "SimdIndexedStore",
    "SimdWholeRegisterLoad", "SimdWholeRegisterStore",
    "SimdUnitStrideFaultOnlyFirstLoad", "SimdUnitStrideSegmentedLoad",
    "SimdUnitStrideSegmentedStore", "SimdUnitStrideSegmentedFaultOnlyFirstLoad",
    "SimdStrideSegmentedLoad", "SimdStrideSegmentedStore", "SimdExt",
    "SimdFloatExt", "SimdConfig",
]


def _add_missing_fus(cluster):
    """Give each O3 instruction queue an FU pool that covers every OpClass.

    The pool is built from FUDesc/FUPool subclasses with class-level
    opList/FUList and assigned to iq.fuPool, so that the objects are parented
    in the SimObject tree. Must run before m5.instantiate().
    """
    from m5.objects import (
        FUPool, FUDesc, OpDesc,
        IntALU, IntMultDiv, FP_ALU, FP_MultDiv, ReadPort, SIMD_Unit,
        Matrix_Unit, System_Unit, PredALU, WritePort, RdWrPort,
    )

    class _AsilomarCatchAllFU(FUDesc):
        # Generic latency: these units make the instructions dispatchable and
        # do not model their timing.
        opList = [OpDesc(opClass=c, opLat=4, pipelined=True)
                  for c in _O3_MISSING_OPCLASSES]
        count = 4

    class _AsilomarFUPool(FUPool):
        # DefaultFUPool's list plus the catch-all unit. Each pool gets fresh
        # instances.
        FUList = [IntALU(), IntMultDiv(), FP_ALU(), FP_MultDiv(), ReadPort(),
                  SIMD_Unit(), Matrix_Unit(), System_Unit(), PredALU(),
                  WritePort(), RdWrPort(), _AsilomarCatchAllFU()]

    n = 0
    for cpu in cluster.cpus:
        for iq in cpu.instQueues:
            iq.fuPool = _AsilomarFUPool()
            n += 1
    print(f">> O3 FU pool replaced on {n} IQ(s): DefaultFUPool + "
          f"{len(_O3_MISSING_OPCLASSES)} previously-unsupported OpClasses")


def main():
    parser = argparse.ArgumentParser(epilog=__doc__)
    parser.add_argument("--workload", type=str, default="ArmTrustedFirmware")
    parser.add_argument("--machine-type", type=str, default="VExpress_GEM5_Foundation")
    parser.add_argument("--num-cores", type=int, default=4)
    parser.add_argument("--cpu-freq", type=str, default="4GHz")
    parser.add_argument("--mem-size", type=str, default="2GiB")
    parser.add_argument("--mem-type", default="DDR3_1600_8x8",
                        choices=ObjectList.mem_list.get_names())
    parser.add_argument("--mem-channels", type=int, default=1)
    parser.add_argument("--mem-ranks", type=int, default=None)
    parser.add_argument("--readfile", type=str, default="")
    parser.add_argument("--checkpoint", action="store_true")
    parser.add_argument("--restore", type=str, default=None)
    parser.add_argument("--switch-o3", action="store_true",
                        help="after restoring, switch execution onto the O3 cores")
    args = parser.parse_args()

    root = Root(full_system=True)
    root.system = create(args)

    # Parameters are read at m5.instantiate(), so complete the FU pool first.
    # Only needed with --switch-o3.
    if args.switch_o3:
        _add_missing_fus(root.system.cpu_cluster[1])

    if args.restore is not None:
        m5.instantiate(args.restore)
    else:
        m5.instantiate()

    if args.switch_o3:
        # Simulate a short slice before switching: switchCpus() directly after
        # instantiate() fails an assertion in the O3 fetch stage's startup.
        # configs/common/Simulation.py does the same.
        m5.simulate(10000)
        pairs = list(zip(root.system.cpu_cluster[0].cpus,
                         root.system.cpu_cluster[1].cpus))
        print(f">> switching {len(pairs)} core(s) onto O3 @ tick {m5.curTick()}")
        m5.switchCpus(root.system, pairs)

    run(args, root.system)


if __name__ == "__m5_main__":
    main()
