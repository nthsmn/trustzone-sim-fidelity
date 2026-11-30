#!/usr/bin/env python3
"""Benchmark harness for OP-TEE side-channel workloads on simulators and boards.

Runs one workload on one or many setups and writes a uniform result record per
(workload, setup). The guest software (TF-A, OP-TEE, Linux) and the workload
script are the same everywhere; setups differ in the platform that executes
them (benchmark/setups.toml, docs/platforms.md).

Usage, from the repo root (simulators inside the dev container, boards from
the host; see docs/reproducing.md):
    benchmark/bench.py list
    benchmark/bench.py run --setup gem5-timing-cpt-a53 --workload covert-channel
    benchmark/bench.py suite --workloads all --setups all-ready --dry-run
    benchmark/bench.py report

Each engine ("qemu", "gem5", "hardware") builds a spawn command for a setup and
a workload; the guest runs workloads/<name>/run.sh, which prints
ASILOMAR-BEGIN/END markers and its metrics. Results go to
benchmark/results/bench/<workload>/<setup>/ (run.json, console.log, raw
simulator output).
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import time
import tomllib
from dataclasses import dataclass, field, asdict
from pathlib import Path

# Repo layout (same as ../env.sh): this file is <root>/benchmark/bench.py,
# simulator sources and builds are under sim_env/, workloads at the top level.
ROOT = Path(os.environ.get("ASILOMAR_ROOT", Path(__file__).resolve().parent.parent))
SIM_ENV = ROOT / "sim_env"
BENCHMARK = ROOT / "benchmark"
SETUPS_TOML = BENCHMARK / "setups.toml"
DRIVER = BENCHMARK / "drive-guest.exp"
# BENCH_RESULTS redirects the output tree, so that a parameter sweep does not
# overwrite the per-(workload, setup) rows under results/bench.
RESULTS = Path(os.environ["BENCH_RESULTS"]) if os.environ.get("BENCH_RESULTS") else BENCHMARK / "results" / "bench"
OPTEE_DIR = Path(os.environ.get("OPTEE_DIR", SIM_ENV / "src" / "optee"))
GEM5_DIR = Path(os.environ.get("GEM5_DIR", SIM_ENV / "src" / "gem5"))
GEM5_TFA = SIM_ENV / "build" / "gem5-tfa"

END_MARKER_RE = r"ASILOMAR-END {name}"


# --------------------------------------------------------------------------- #
# Registry
# --------------------------------------------------------------------------- #
@dataclass(frozen=True)
class Setup:
    id: str
    engine: str
    summary: str
    fidelity: str
    status: str
    raw: dict = field(default_factory=dict)


def load_setups() -> dict[str, Setup]:
    with open(SETUPS_TOML, "rb") as fh:
        data = tomllib.load(fh)
    out: dict[str, Setup] = {}
    for sid, cfg in data.get("setups", {}).items():
        out[sid] = Setup(
            id=sid,
            engine=cfg["engine"],
            summary=cfg.get("summary", ""),
            fidelity=cfg.get("fidelity", "?"),
            status=cfg.get("status", "?"),
            raw=cfg,
        )
    return out


def load_workload(name: str) -> dict:
    wdir = ROOT / "workloads" / name
    runsh = wdir / "run.sh"
    if not runsh.is_file():
        sys.exit(f"workload '{name}' has no run.sh at {runsh}")
    meta = {}
    mpath = wdir / "meta.toml"
    if mpath.is_file():
        with open(mpath, "rb") as fh:
            meta = tomllib.load(fh)
    return {"name": name, "dir": wdir, "run_sh": runsh, "meta": meta}


# --------------------------------------------------------------------------- #
# Engine launch-command builders
# --------------------------------------------------------------------------- #
def _make_qemu_check_args() -> str:
    """Resolve QEMU_CHECK_ARGS exactly as OP-TEE's `make check` would."""
    printer = "print-%:\n\t$(info $($*))\n\t@:\n"
    proc = subprocess.run(
        ["make", "-s", "-C", str(OPTEE_DIR / "build"),
         "-f", "Makefile", "-f", "/dev/stdin", "print-QEMU_CHECK_ARGS"],
        input=printer, capture_output=True, text=True, check=True,
    )
    return proc.stdout.strip()


def build_qemu_spawn(setup: Setup, outdir: Path) -> tuple[str, dict]:
    qemu_bin = ROOT / setup.raw["qemu_bin"]
    if not qemu_bin.is_file():
        sys.exit(f"{setup.id}: QEMU binary missing: {qemu_bin}")
    check_args = _make_qemu_check_args()
    extra = setup.raw.get("qemu_extra_args", "")
    # QEMU must run from the directory holding bl1.bin, Image and rootfs.cpio.gz.
    bin_dir = OPTEE_DIR / "out" / "bin"
    cmd = f"cd {shlex.quote(str(bin_dir))} && {shlex.quote(str(qemu_bin))} {check_args} {extra}"
    return cmd, {"qemu_bin": str(qemu_bin)}


GEM5_CPT = SIM_ENV / "build" / "gem5-cpt"


def _gem5_binary(setup: Setup) -> Path:
    """The gem5.opt this setup runs.

    Defaults to the in-tree build. A setup can pin another build with
    `gem5_bin` (absolute or repo-relative), so that a patched gem5 is a separate
    binary and the setups measured with the unpatched one stay reproducible.
    """
    pinned = setup.raw.get("gem5_bin")
    if pinned:
        p = Path(pinned)
        return p if p.is_absolute() else ROOT / p
    return GEM5_DIR / "build" / "ARM" / "gem5.opt"


def build_gem5_restore_spawn(setup: Setup, workload: dict, outdir: Path) -> tuple[str, dict]:
    """Restore a gem5 checkpoint and deliver the workload with `m5 readfile`.

    The checkpoint is taken once, after boot, on a fast CPU model. At restore
    the guest's S99checkpoint init script fetches the file passed as --readfile,
    here the workload's run.sh, so any workload runs from the same checkpoint.
    """
    gem5_bin = _gem5_binary(setup)
    # Each cache profile has its own checkpoint, taken under that cache
    # configuration; the profile is also passed to cpt_switch_fs.py.
    profile = setup.raw.get("cache_profile", "default")
    cpt_link = "cpt-latest" if profile == "default" else f"cpt-{profile}-latest"
    # `gem5_cpt` pins a checkpoint by name (under sim_env/build/gem5-cpt/)
    # instead of following the "-latest" link, which a rebuild re-points.
    cpt_link = setup.raw.get("gem5_cpt", cpt_link)
    cpt = GEM5_CPT / cpt_link
    # A checkpoint only restores with the initramfs it was booted with, so a
    # setup that pins a checkpoint pins its rootfs too (`gem5_initrd`).
    initrd = GEM5_CPT / setup.raw.get("gem5_initrd", "rootfs-cpt.cpio")
    if not gem5_bin.is_file():
        sys.exit(f"{setup.id}: gem5 binary missing: {gem5_bin}")
    if not cpt.exists() or not (GEM5_CPT / "binaries" / "fip.bin").is_file():
        sys.exit(f"{setup.id}: no '{profile}' checkpoint at {cpt}; create it with "
                 f"GEM5_CACHE_PROFILE={profile} sim_env/scripts/make-gem5-checkpoint.sh "
                 f"(see docs/reproducing.md)")

    m5out = outdir / "m5out"
    config = SIM_ENV / "configs" / "gem5" / "checkpoint" / "cpt_switch_fs.py"
    readfile = workload["run_sh"]
    # cpt_switch_fs.py always instantiates both CPU sets (the TimingSimpleCPU
    # boot cores and the switched-out O3 cores) and the full cache hierarchy, so
    # the checkpoint and every restore share one object graph. --switch-o3 moves
    # execution to the O3 cores after the restore.
    switch = "--switch-o3" if setup.raw.get("gem5_cpu", "o3") == "o3" else ""
    with_pmu = "1" if setup.raw.get("with_pmu") else "0"
    env = (f"GEM5_DIR={shlex.quote(str(GEM5_DIR))} "
           f"OPTEE_DIR={shlex.quote(str(OPTEE_DIR))} "
           f"M5_PATH={shlex.quote(str(GEM5_CPT))} "
           f"TFA_INITRD={shlex.quote(str(initrd))} "
           f"GEM5_CACHE_PROFILE={shlex.quote(profile)} "
           f"GEM5_WITH_PMU={with_pmu}")
    # The overrides below are parameters, not graph structure: they restore
    # against the checkpoint of the base profile.
    # L2 replacement policy.
    l2_rp = setup.raw.get("l2_rp", "")
    if l2_rp:
        env += f" GEM5_L2_RP={shlex.quote(l2_rp)}"
    # L2 clusivity.
    l2_clusivity = setup.raw.get("l2_clusivity", "")
    if l2_clusivity:
        env += f" GEM5_L2_CLUSIVITY={shlex.quote(l2_clusivity)}"
    # Guest PMU on the switched-in O3 cores. Without it they keep gem5's dummy
    # PMU and the counters carry no data (see mark_dead_pmu).
    if setup.raw.get("o3_pmu"):
        env += " GEM5_O3_PMU=1"
    # L1D writeback_clean: whether clean lines evicted from the L1D are written
    # to the next level. Under a mostly-exclusive L2 this is the only way a
    # read-only footprint reaches the L2. Three states: omitted inherits the
    # profile's default, true forces it on, false forces it off. cpt_switch_fs.py
    # refuses an exclusive L2 without clean writeback unless
    # GEM5_ALLOW_BROKEN_CACHE=1 is set, so `false` sets both: this is how the
    # "default" configurations (the pairing gem5 ships) are requested.
    wb_clean = setup.raw.get("l1d_writeback_clean", None)
    if wb_clean is True:
        env += " GEM5_L1D_WB_CLEAN=1"
    elif wb_clean is False:
        env += " GEM5_L1D_WB_CLEAN=0 GEM5_ALLOW_BROKEN_CACHE=1"
    # Cache latencies and prefetcher.
    cache_lat = setup.raw.get("cache_lat", "")
    if cache_lat:
        env += f" GEM5_CACHE_LAT={shlex.quote(cache_lat)}"
    prefetch = setup.raw.get("prefetch", "")
    if prefetch:
        env += f" GEM5_PREFETCH={shlex.quote(prefetch)}"
    cmd = (
        f"{env} {shlex.quote(str(gem5_bin))} -d {shlex.quote(str(m5out))} "
        f"{shlex.quote(str(config))} --workload ArmTrustedFirmware "
        f"--machine-type VExpress_GEM5_Foundation "
        f"--num-cores 4 --mem-size 2GiB "
        f"--restore {shlex.quote(str(cpt.resolve()))} "
        f"--readfile {shlex.quote(str(readfile))} {switch}"
    )
    terminal = m5out / "system.terminal"
    return cmd, {"gem5_bin": str(gem5_bin), "m5out": str(m5out),
                 "cpu": setup.raw.get("gem5_cpu", "o3"), "switched": bool(switch),
                 "cache_profile": profile, "cpt_link": cpt_link,
                 "initrd": initrd.name,
                 "l2_rp": l2_rp or "(profile default)",
                 "l2_clusivity": l2_clusivity or "(profile default)",
                 "terminal": str(terminal), "restored_from": str(cpt.resolve()),
                 "readfile": str(readfile)}


def build_gem5_spawn(setup: Setup, workload: dict, outdir: Path) -> tuple[str, dict]:
    """gem5 spawn command: checkpoint restore, or a cold boot without it.

    No setup in the registry uses the cold boot (it takes hours on the timing
    models); it remains available for a setup without `gem5_restore`.
    """
    if setup.raw.get("gem5_restore"):
        return build_gem5_restore_spawn(setup, workload, outdir)
    gem5_bin = _gem5_binary(setup)
    if not gem5_bin.is_file():
        sys.exit(f"{setup.id}: gem5 binary missing: {gem5_bin}")
    fip = GEM5_TFA / "binaries" / "fip.bin"
    base_initrd = GEM5_TFA / "rootfs-uncomp.cpio"
    if not fip.is_file() or not base_initrd.is_file():
        sys.exit(f"{setup.id}: gem5 firmware missing in {GEM5_TFA} (see docs/reproducing.md)")

    # gem5 writes the guest console to m5out/system.terminal, not to stdout, so
    # it cannot be driven interactively like QEMU. The workload is built into
    # the rootfs as an init script that runs at boot, and the terminal file is
    # polled for the end marker.
    initrd = _build_gem5_initrd(workload, base_initrd, outdir)

    m5out = outdir / "m5out"
    cpu = setup.raw.get("gem5_cpu", "atomic")
    extra = setup.raw.get("gem5_extra_args", "")
    config = SIM_ENV / "configs" / "gem5" / "tfa-optee" / "tfa_optee_fs.py"
    env = (f"GEM5_DIR={shlex.quote(str(GEM5_DIR))} "
           f"OPTEE_DIR={shlex.quote(str(OPTEE_DIR))} "
           f"M5_PATH={shlex.quote(str(GEM5_TFA))} "
           f"TFA_INITRD={shlex.quote(str(initrd))}")
    cmd = (
        f"{env} {shlex.quote(str(gem5_bin))} -d {shlex.quote(str(m5out))} "
        f"{shlex.quote(str(config))} --workload ArmTrustedFirmware "
        f"--machine-type VExpress_GEM5_Foundation "
        f"--cpu {shlex.quote(cpu)} --num-cores 4 --mem-size 2GiB {extra}"
    )
    terminal = m5out / "system.terminal"
    return cmd, {"gem5_bin": str(gem5_bin), "m5out": str(m5out), "cpu": cpu,
                 "terminal": str(terminal), "initrd": str(initrd)}


def _build_gem5_initrd(workload: dict, base_initrd: Path, outdir: Path) -> Path:
    """Build a per-workload initramfs of exactly the size of base_initrd.

    The device tree inside fip.bin hard-codes linux,initrd-end to the length of
    the reference cpio, so the result is padded to that length. The workload's
    run.sh is appended to the OP-TEE rootfs as the S99asilomar init script.
    """
    name = workload["name"]
    run_sh = workload["run_sh"].read_text()
    # Buildroot calls init scripts with "start" or "stop"; run on start.
    s99 = ("#!/bin/sh\ncase \"$1\" in\nstart)\n"
           + run_sh
           + "\n;;\nesac\nexit 0\n")

    target_len = base_initrd.stat().st_size
    out = outdir / "initrd.cpio"

    # `cpio -oA` appends to the archive, which keeps the original device nodes
    # and permissions; unpacking and repacking would need root for mknod.
    import tempfile, shutil, subprocess as sp
    pristine = OPTEE_DIR / "out-br" / "images" / "rootfs.cpio"
    shutil.copyfile(pristine, out)
    with tempfile.TemporaryDirectory() as td:
        tdp = Path(td)
        (tdp / "etc/init.d").mkdir(parents=True)
        s99path = tdp / "etc/init.d/S99asilomar"
        s99path.write_text(s99)
        s99path.chmod(0o755)
        sp.run(["cpio", "-oA", "-H", "newc", "--quiet", "-F", str(out)],
               input=b"etc/init.d/S99asilomar\n", cwd=td, check=True,
               stderr=sp.DEVNULL)
    packed_len = out.stat().st_size
    if packed_len > target_len:
        sys.exit(f"workload '{name}' rootfs too large "
                 f"({packed_len} > {target_len}); regenerate the gem5 DTB for a "
                 f"bigger initrd window (see docs/reproducing.md)")
    with open(out, "ab") as fh:
        fh.write(b"\x00" * (target_len - packed_len))
    return out


# --------------------------------------------------------------------------- #
# Hardware engine (boards over SSH)
# --------------------------------------------------------------------------- #
# A board runs the same workloads/<name>/run.sh as the simulators: the script,
# with the setup's environment prepended, is piped to `sh -s` over SSH and the
# same markers and metrics are parsed from its output. Addresses and
# credentials come from benchmark/boards.env (not tracked; template in
# boards.env.example). The PI_* keys are the defaults; a setup overrides them
# with ssh_host / ssh_user / ssh_dir / ssh_pass_var.
BOARDS_ENV = BENCHMARK / "boards.env"
RPI_DEFAULTS = {"PI_HOST": "192.0.2.11", "PI_USER": "root",
                "PI_DIR": "/root/asilomar", "PI_PASS": ""}
COVERT_BUILD = SIM_ENV / "build" / "covert"
# Filled from --guest-env on the command line; see run_one().
_GUEST_ENV_OVERRIDE: dict = {}
# Workloads that need a guest binary staged (into the QEMU rootfs, or copied to
# a board). The name is historical: not all of them are covert channels.
_COVERT_WORKLOADS = ("covert-channel", "covert-set",
                     "covert-oracle",
                     "flush-reload",
                     "evict-reload",
                     "cache-curve", "spectre-v1", "covert-shmline",
                     "tee-timing")

# Normal-world-only workloads: they need their binary but no trusted
# application.
_NO_TEE_WORKLOADS = ("flush-reload", "evict-reload",
                     "cache-curve", "spectre-v1")
# The binary each workload's run.sh executes; covert_recv when not listed.
_COVERT_RECEIVER = {"covert-set": "covert_setrecv",
                    "covert-shmline": "shmline",
                    "flush-reload": "flushreload",
                    "evict-reload": "evictreload",
                    "cache-curve": "cachecurve",
                    "spectre-v1": "spectrev1",
                    "tee-timing": "teetiming"}


def _rpi_config(setup: Setup) -> dict:
    """SSH settings of a `hardware` setup.

    Defaults come from boards.env (PI_HOST, PI_USER, PI_DIR, PI_PASS); a setup
    overrides host, user and directory in setups.toml. That file is tracked, so
    a password is never written there: `ssh_pass_var` names a key of boards.env,
    or an environment variable, that holds it. An empty password means SSH keys.
    """
    cfg = dict(RPI_DEFAULTS)
    extra: dict[str, str] = {}
    if BOARDS_ENV.is_file():
        for line in BOARDS_ENV.read_text(errors="replace").splitlines():
            line = line.strip()
            if line.startswith("export "):
                line = line[len("export "):]
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, _, v = line.partition("=")
            k, v = k.strip(), v.strip().strip('"').strip("'")
            if k in cfg:
                cfg[k] = v
            else:
                extra[k] = v
    for key, field in (("PI_HOST", "ssh_host"), ("PI_USER", "ssh_user"),
                       ("PI_DIR", "ssh_dir"), ("PI_PASS", "ssh_pass")):
        if setup.raw.get(field):
            cfg[key] = str(setup.raw[field])
    # The environment takes precedence over boards.env.
    var = setup.raw.get("ssh_pass_var")
    if var:
        val = os.environ.get(var) or extra.get(var)
        if not val:
            sys.exit(f"{setup.id}: ssh_pass_var={var} is set but {var} was found "
                     f"neither in the environment nor in {BOARDS_ENV}")
        cfg["PI_PASS"] = val
    return cfg


def _ssh_argv(cfg: dict) -> tuple[list[str], dict]:
    opts = ["-o", "StrictHostKeyChecking=accept-new", "-o", "ConnectTimeout=10"]
    target = f'{cfg["PI_USER"]}@{cfg["PI_HOST"]}'
    env = dict(os.environ)
    if cfg["PI_PASS"]:
        env["SSHPASS"] = cfg["PI_PASS"]
        return ["sshpass", "-e", "ssh", *opts, target], env
    return ["ssh", *opts, target], env


def _ssh_run(cfg: dict, remote_cmd: str, timeout: int = 30):
    ssh, env = _ssh_argv(cfg)
    return subprocess.run([*ssh, remote_cmd], env=env, capture_output=True,
                          text=True, timeout=timeout)


def _scp(cfg: dict, local: Path, remote: str) -> bool:
    opts = ["-o", "StrictHostKeyChecking=accept-new", "-o", "ConnectTimeout=10"]
    target = f'{cfg["PI_USER"]}@{cfg["PI_HOST"]}:{remote}'
    env = dict(os.environ)
    if cfg["PI_PASS"]:
        env["SSHPASS"] = cfg["PI_PASS"]
        argv = ["sshpass", "-e", "scp", *opts, str(local), target]
    else:
        argv = ["scp", *opts, str(local), target]
    r = subprocess.run(argv, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        print(f"   scp {local.name} -> {remote}: FAILED ({r.stderr.strip()})",
              file=sys.stderr)
    return r.returncode == 0


def _deploy_rpi(setup: Setup, workload: dict) -> None:
    """Copy the binaries a workload needs to the board (idempotent).

    The static binaries and the trusted applications come from
    sim_env/build/covert/ (workloads/covert-channel/build.sh). Exits only if
    the board is unreachable; a missing binary is a warning, and the workload
    then reports rc=127 or pmu_available=0.
    """
    cfg = _rpi_config(setup)
    name = workload["name"]
    try:
        probe = _ssh_run(cfg, "echo asilomar-ok", timeout=15)
    except (subprocess.TimeoutExpired, FileNotFoundError) as e:
        sys.exit(f"cannot reach board {cfg['PI_USER']}@{cfg['PI_HOST']} ({e})")
    if "asilomar-ok" not in probe.stdout:
        sys.exit(f"SSH to {cfg['PI_USER']}@{cfg['PI_HOST']} failed: "
                 f"{(probe.stderr or probe.stdout).strip()}")
    print(f">> [{setup.id}] board reachable — deploying artifacts for {name}")
    # Kill what an interrupted run left behind: killing the local harness does
    # not kill the remote side of `ssh ... sh -s`, and a leftover workload both
    # disturbs the next measurement and keeps its binary busy for the copy.
    _ssh_run(cfg, "for p in xtest pmustat flushreload covert_recv "
                  "covert_setrecv evictreload cachecurve spectrev1 "
                  "shmline teetiming; "
                  "do killall -9 $p 2>/dev/null; done; exit 0",
             timeout=20)
    _ssh_run(cfg, "mkdir -p /usr/bin /lib/optee_armtz", timeout=15)

    need_recv = name in _COVERT_WORKLOADS
    recv = _COVERT_RECEIVER.get(name, "covert_recv")
    if need_recv and (COVERT_BUILD / recv).is_file():
        if _scp(cfg, COVERT_BUILD / recv, f"/usr/bin/{recv}"):
            _ssh_run(cfg, f"chmod +x /usr/bin/{recv}", timeout=15)
    elif need_recv:
        print(f"   !! {COVERT_BUILD/recv} missing — run "
              f"workloads/covert-channel/build.sh", file=sys.stderr)
    if name in ("xtest", "xtest-min"):
        # The xtest workloads read the core PMU through pmustat.
        meter = "pmustat"
        if (COVERT_BUILD / meter).is_file():
            if _scp(cfg, COVERT_BUILD / meter, f"/usr/bin/{meter}"):
                _ssh_run(cfg, f"chmod +x /usr/bin/{meter}", timeout=15)
        else:
            print(f"   !! {COVERT_BUILD/meter} missing — run "
                  f"workloads/covert-channel/build.sh", file=sys.stderr)
        chk = _ssh_run(cfg, "command -v xtest || true", timeout=15)
        if "xtest" not in chk.stdout:
            print(f"   !! xtest not on the board — the {name} workload will "
                  "report rc=127 (install optee_test)", file=sys.stderr)
    if need_recv and name not in _NO_TEE_WORKLOADS:
        # Stage every trusted application of the build, not only the
        # Prime+Count sender: tee-timing has its own.
        staged = []
        for ta in sorted(COVERT_BUILD.glob("*.ta")):
            if _scp(cfg, ta, f"/lib/optee_armtz/{ta.name}"):
                # scp creates the file under the remote umask, which can leave
                # it unreadable for tee-supplicant; opening a session then
                # fails with 0xffff0008 (item not found).
                _ssh_run(cfg, f"chmod 444 /lib/optee_armtz/{ta.name}",
                         timeout=15)
                staged.append(ta.name)
        if staged:
            print(f"   staged TAs: {' '.join(staged)}")
        else:
            print(f"   !! no TA staged (looked in {COVERT_BUILD})",
                  file=sys.stderr)


def _board_clock(cfg: dict) -> dict:
    """Core clock and cpufreq governor at run time, stored in every board row.

    Timing ratios depend on the core clock: DRAM latency is fixed in
    nanoseconds while the L1 hit time scales with the clock, so the same board
    gives different ratios at different operating points.
    """
    r = _ssh_run(cfg, "cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq "
                      "2>/dev/null; cat /sys/devices/system/cpu/cpu0/cpufreq/"
                      "scaling_governor 2>/dev/null", timeout=15)
    out = (r.stdout or "").split()
    info = {}
    if out and out[0].isdigit():
        info["cpu_khz"] = int(out[0])
    if len(out) > 1:
        info["cpu_governor"] = out[1]
    return info


def build_hw_spawn(setup: Setup, workload: dict, outdir: Path) -> tuple[str, dict]:
    cfg = _rpi_config(setup)
    run_sh = workload["run_sh"]
    display = f'ssh {cfg["PI_USER"]}@{cfg["PI_HOST"]} sh -s < {run_sh}'
    info = {"ssh_host": cfg["PI_HOST"], "ssh_user": cfg["PI_USER"],
            "ssh_dir": cfg["PI_DIR"], "run_sh": str(run_sh)}
    info.update(_board_clock(cfg))
    return display, info


def _run_hardware(setup: Setup, run_sh: Path, console_log: Path,
                  end_marker: str, outdir: Path, hard_to: int):
    """Pipe run.sh to `sh -s` on the board over SSH; parse markers from stdout."""
    cfg = _rpi_config(setup)
    ssh, env = _ssh_argv(cfg)
    timed_out = False
    with open(run_sh, "rb") as inp, open(console_log, "wb") as clog:
        proc = subprocess.Popen([*ssh, "sh -s"], stdin=inp, stdout=clog,
                                stderr=subprocess.STDOUT,
                                start_new_session=True, env=env)
        deadline = time.time() + hard_to
        while True:
            try:
                proc.wait(timeout=_POLL_SECS)
                break
            except subprocess.TimeoutExpired:
                pass
            if time.time() > deadline:
                print(f"!! hardware hard timeout ({hard_to}s) — killing SSH",
                      file=sys.stderr)
                _kill_group(proc)
                timed_out = True
                break
    text = console_log.read_text(errors="replace")
    if re.search(end_marker + r" rc=0", text):
        rc = 0
    elif re.search(end_marker + r" rc=[1-9]", text):
        rc = 1
    elif timed_out:
        rc = 124
    else:
        rc = proc.returncode or 1
    return rc, text


# --------------------------------------------------------------------------- #
# Runner
# --------------------------------------------------------------------------- #
# Cap on the output size of one run (BENCH_MAX_RUN_GB), so that a runaway
# simulator trace cannot fill the disk.
MAX_RUN_BYTES = int(os.environ.get("BENCH_MAX_RUN_GB", "5")) * 1024**3
_POLL_SECS = 10


def _dir_size(path: Path) -> int:
    total = 0
    for p in path.rglob("*"):
        try:
            total += p.stat().st_size
        except OSError:
            pass
    return total


def _run_guarded(argv, clog, outdir: Path, hard_to: int) -> int:
    """Run argv in its own process group; kill it on timeout or size blowup."""
    proc = subprocess.Popen(argv, stdout=clog, stderr=subprocess.STDOUT,
                            start_new_session=True)
    deadline = time.time() + hard_to
    while True:
        try:
            return proc.wait(timeout=_POLL_SECS)
        except subprocess.TimeoutExpired:
            pass
        if time.time() > deadline:
            print(f"!! hard timeout ({hard_to}s) — killing run", file=sys.stderr)
            _kill_group(proc)
            return 124
        if _dir_size(outdir) > MAX_RUN_BYTES:
            print(f"!! output exceeded {MAX_RUN_BYTES // 1024**3} GB — killing run",
                  file=sys.stderr)
            _kill_group(proc)
            return 125


def _run_gem5_autorun(spawn_cmd, console_log: Path, terminal: Path,
                      end_marker: str, outdir: Path, hard_to: int):
    """Spawn gem5 and poll its terminal file for the workload's end marker.

    Returns (rc, guest_console_text). rc: 0 ok, 1 guest failure, 124 timeout,
    125 size cap.
    """
    ok_re = re.compile(end_marker + r" rc=0")
    fail_re = re.compile(end_marker + r" rc=[1-9]")
    panic_re = re.compile(r"Kernel panic|Undefined Instruction|Unable to handle kernel")
    # Remove the previous m5out first: a terminal file left by an earlier run
    # of the same (setup, workload) would match the end marker immediately.
    m5out_dir = terminal.parent
    if m5out_dir.is_dir():
        shutil.rmtree(m5out_dir, ignore_errors=True)
    with open(console_log, "wb") as clog:
        # `exec env` makes the child process gem5 itself. With a plain `sh -c`
        # the shell stays in the process group and the SIGUSR1 sent for the
        # stats dump (_gem5_dump_stats) kills it, which ends the run before
        # gem5 has written its statistics.
        proc = subprocess.Popen(["sh", "-c", "exec env " + spawn_cmd],
                                stdout=clog, stderr=subprocess.STDOUT,
                                start_new_session=True)
        deadline = time.time() + hard_to
        rc = None
        while True:
            done = proc.poll()
            text = terminal.read_text(errors="replace") if terminal.is_file() else ""
            if ok_re.search(text):
                print(">> gem5 workload done (marker seen) — stopping gem5")
                _gem5_dump_stats(proc, terminal.parent)
                _kill_group(proc, m5out_dir)
                rc = 0
                break
            if fail_re.search(text) or panic_re.search(text):
                print(">> gem5 guest failure marker seen — stopping gem5", file=sys.stderr)
                _kill_group(proc, m5out_dir)
                rc = 1
                break
            if done is not None:
                # gem5 exited on its own without the marker.
                rc = 0 if ok_re.search(text) else 1
                break
            if time.time() > deadline:
                print(f"!! gem5 hard timeout ({hard_to}s)", file=sys.stderr)
                # Dump the statistics before the kill, so that an incomplete
                # row still carries the model counters.
                _gem5_dump_stats(proc, terminal.parent)
                _kill_group(proc, m5out_dir)
                rc = 124
                break
            if _dir_size(outdir) > MAX_RUN_BYTES:
                print(f"!! gem5 output exceeded {MAX_RUN_BYTES // 1024**3} GB", file=sys.stderr)
                _kill_group(proc, m5out_dir)
                rc = 125
                break
            time.sleep(_POLL_SECS)
    text = terminal.read_text(errors="replace") if terminal.is_file() else ""
    return rc, text


def _gem5_dump_stats(proc, m5out: Path, timeout: float = 120.0) -> bool:
    """Make gem5 write stats.txt before it is killed.

    gem5 is stopped with SIGKILL and so never runs its exit-time statistics
    dump. Its SIGUSR1 handler schedules a dump without resetting the counters
    or exiting: send SIGUSR1, wait for the end of the block, and let the caller
    kill the process. Returns True if a complete block was written.
    """
    stats = m5out / "stats.txt"
    before = stats.stat().st_size if stats.is_file() else 0
    try:
        os.killpg(os.getpgid(proc.pid), signal.SIGUSR1)
    except OSError:
        return False
    end_marker = "End Simulation Statistics"
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            break
        if stats.is_file() and stats.stat().st_size > before:
            tail = stats.read_text(errors="replace")[-4096:]
            if end_marker in tail:
                print(f">> gem5 stats dumped via SIGUSR1 "
                      f"({stats.stat().st_size:,} B)")
                return True
        time.sleep(0.5)
    print(">> gem5 SIGUSR1 stats dump did not complete in time", file=sys.stderr)
    return False


def _kill_group(proc, outdir=None):
    """Kill the spawned process group, then any gem5 that survived it.

    If the wrapper shell exits first, gem5 is reparented and no longer
    reachable through the process group; it would keep simulating the idle
    guest and load the host for the following runs. `outdir` limits the sweep
    to the gem5 started with this run's `-d <m5out>`, so that a concurrent
    run is never touched.
    """
    try:
        os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    except OSError:
        proc.kill()
    try:
        proc.wait(timeout=30)
    except subprocess.TimeoutExpired:
        pass
    if outdir is None:
        return
    needle = f"-d {os.path.abspath(str(outdir))}"
    try:
        out = subprocess.run(["ps", "-eo", "pid,args"], capture_output=True,
                             text=True, timeout=15).stdout
    except (OSError, subprocess.SubprocessError):
        return
    for line in out.splitlines():
        if "gem5.opt" not in line or needle not in line:
            continue
        try:
            pid = int(line.split(None, 1)[0])
        except (ValueError, IndexError):
            continue
        if pid == proc.pid:
            continue
        try:
            os.kill(pid, signal.SIGKILL)
            print(f">> swept orphaned gem5 pid {pid}", file=sys.stderr)
        except OSError:
            pass


def run_one(setup: Setup, workload: dict, outdir: Path | None = None) -> dict:
    name = workload["name"]
    if outdir is None:
        outdir = RESULTS / name / setup.id
    outdir.mkdir(parents=True, exist_ok=True)
    console_log = outdir / "console.log"

    # Guest environment: `export K=V` lines are prepended to the workload
    # script, so that a setup can size the workload to its platform (e.g.
    # COVERT_KIB to the L2 size). Every engine runs this one effective script.
    guest_env = dict(setup.raw.get("guest_env", {}))
    # --guest-env takes precedence over the setup's values, so a parameter can
    # be swept without editing setups.toml.
    guest_env.update(_GUEST_ENV_OVERRIDE)
    if guest_env:
        body = workload["run_sh"].read_text()
        exports = "".join(f"export {k}={shlex.quote(str(v))}\n"
                          for k, v in guest_env.items())
        if body.startswith("#!"):
            nl = body.index("\n") + 1
            body = body[:nl] + exports + body[nl:]
        else:
            body = exports + body
        eff = outdir / "run.effective.sh"
        eff.write_text(body)
        workload = {**workload, "run_sh": eff}

    meta = workload["meta"]
    # A setup's `timeout` replaces the workload's own.
    to = int(setup.raw.get("timeout", meta.get("timeout", 3600)))
    # --timeout-minutes can only shorten it. It bounds the workload phase; the
    # QEMU driver has a separate boot timeout of the same length.
    _ovr = os.environ.get("BENCH_TIMEOUT_OVERRIDE")
    if _ovr:
        to = min(to, int(_ovr))
    boot_to = work_to = to
    end_marker = END_MARKER_RE.format(name=re.escape(name))

    t0 = time.time()
    if setup.engine == "qemu":
        spawn_cmd, info = build_qemu_spawn(setup, outdir)
        print(f">> [{setup.id}] {setup.summary}")
        print(f">> spawn: {spawn_cmd[:160]}{'...' if len(spawn_cmd) > 160 else ''}")
        # QEMU puts the guest console on stdout: drive it interactively.
        argv = ["expect", "-f", str(DRIVER), spawn_cmd, str(workload["run_sh"]),
                end_marker, str(boot_to), str(work_to)]
        with open(console_log, "wb") as clog:
            rc = _run_guarded(argv, clog, outdir, max(boot_to, work_to) + 300)
        console_text = console_log.read_text(errors="replace")
    elif setup.engine == "gem5":
        spawn_cmd, info = build_gem5_spawn(setup, workload, outdir)
        print(f">> [{setup.id}] {setup.summary}")
        print(f">> spawn: {spawn_cmd[:160]}{'...' if len(spawn_cmd) > 160 else ''}")
        # gem5 writes the guest console to a terminal file: poll it.
        rc, console_text = _run_gem5_autorun(
            spawn_cmd, console_log, Path(info["terminal"]), end_marker,
            outdir, max(boot_to, work_to) + 300)
    elif setup.engine == "hardware":
        spawn_cmd, info = build_hw_spawn(setup, workload, outdir)
        print(f">> [{setup.id}] {setup.summary}")
        print(f">> spawn: {spawn_cmd[:160]}{'...' if len(spawn_cmd) > 160 else ''}")
        rc, console_text = _run_hardware(
            setup, workload["run_sh"], console_log, end_marker, outdir,
            max(boot_to, work_to) + 60)
    else:
        sys.exit(f"unknown engine {setup.engine!r} for setup {setup.id}")
    wall = time.time() - t0

    ok = rc == 0
    metrics = extract_metrics(console_text, meta)
    # Void the PMU values that are not measurements: events that read exactly
    # 0, then a PMU whose events all read 2^31-1.
    metrics = mark_unsupported_pmu(metrics)
    metrics = mark_dead_pmu(metrics)
    if metrics.get("pmu_dead"):
        print(f"!! [{setup.id}] every PMU event read 2147483647 (2^31-1): the "
              f"cores that ran the workload have no PMU behind their registers "
              f"(gem5 O3 without GEM5_O3_PMU). Counts voided.")
    # A setup that asks for the guest PMU and gets pmu_available=0 was most
    # likely restored from a checkpoint taken without GEM5_WITH_PMU=1 (the
    # default of make-gem5-checkpoint.sh). Nothing else reports this, and the
    # refill metrics would read as a null result.
    if setup.raw.get("with_pmu") and str(metrics.get("pmu_available")) == "0":
        print(f"!! [{setup.id}] with_pmu=true but the guest reports "
              f"pmu_available=0: the PMU metrics of this row are not "
              f"measurements. If this is a checkpoint setup, the checkpoint was "
              f"probably taken without GEM5_WITH_PMU=1; rebuild it with that "
              f"set. Restored: {info.get('cpt_link', '(n/a)')}", file=sys.stderr)
    if setup.engine == "gem5":
        metrics.update(gem5_stats(Path(info["m5out"])))

    record = {
        "setup": setup.id,
        "engine": setup.engine,
        "fidelity": setup.fidelity,
        "workload": name,
        "ok": ok,
        "wall_seconds": round(wall, 1),
        "driver_rc": rc,
        "metrics": metrics,
        "spawn_cmd": spawn_cmd,
        "info": info,
    }
    (outdir / "run.json").write_text(json.dumps(record, indent=2))
    status = "OK " if ok else "FAIL"
    print(f">> [{setup.id}] {status} in {wall:.0f}s  metrics={metrics}\n")
    return record


# --------------------------------------------------------------------------- #
# Prerequisites, repeats, aggregation
# --------------------------------------------------------------------------- #
_INJECTED_QEMU_COVERT = False


def ensure_prereqs(setup: Setup, workload: dict) -> None:
    """Best effort: make the target able to run this workload.

    Exits only on an unrecoverable prerequisite (an unreachable board). Other
    gaps are warnings, and the workload then reports rc=127 or pmu_available=0.
    """
    global _INJECTED_QEMU_COVERT
    name = workload["name"]
    if setup.engine == "hardware":
        _deploy_rpi(setup, workload)
        return
    if setup.engine == "qemu" and name in _COVERT_WORKLOADS and not _INJECTED_QEMU_COVERT:
        # The console driver cannot deliver binaries, so the workload binaries
        # and trusted applications are added to the QEMU rootfs, once per
        # harness invocation.
        if (COVERT_BUILD / "covert_recv").is_file():
            script = SIM_ENV / "scripts" / "covert-rootfs.sh"
            print(f">> [{setup.id}] ensuring covert receiver in the QEMU rootfs")
            r = subprocess.run(["bash", str(script), "qemu"],
                               capture_output=True, text=True)
            if r.returncode != 0:
                print(f"   !! covert-rootfs.sh failed: {r.stderr.strip()}",
                      file=sys.stderr)
            _INJECTED_QEMU_COVERT = True
        else:
            print(f"   !! {COVERT_BUILD/'covert_recv'} missing — run "
                  f"workloads/covert-channel/build.sh first", file=sys.stderr)
    # On gem5 the binaries are part of the checkpoint's rootfs
    # (build-gem5-checkpoint-fw.sh) and cannot be added here.


def _to_float(v):
    """Coerce a parsed metric to float, or None if it isn't numeric."""
    if isinstance(v, bool) or v is None:
        return None
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def aggregate_records(setup: Setup, workload: dict, recs: list[dict]) -> dict:
    """Fold N per-repeat records into one aggregate (mean/sd per numeric metric)."""
    name = workload["name"]
    keys: set[str] = set()
    for r in recs:
        keys |= set((r.get("metrics") or {}).keys())
    magg: dict = {}
    for k in sorted(keys):
        raws = [(r.get("metrics") or {}).get(k) for r in recs]
        nums = [x for x in (_to_float(v) for v in raws) if x is not None]
        if nums:
            m = sum(nums) / len(nums)
            sd = (sum((x - m) ** 2 for x in nums) / len(nums)) ** 0.5
            magg[k] = {"mean": m, "sd": sd, "n": len(nums), "values": nums}
        else:
            magg[k] = {"raw": raws[-1], "n": 0}
    walls = [r.get("wall_seconds") for r in recs
             if isinstance(r.get("wall_seconds"), (int, float))]
    return {
        "setup": setup.id, "engine": setup.engine, "fidelity": setup.fidelity,
        "workload": name, "repeat": len(recs),
        "ok_count": sum(1 for r in recs if r.get("ok")),
        "ok": bool(recs) and all(r.get("ok") for r in recs),
        "wall_seconds_mean": round(sum(walls) / len(walls), 1) if walls else None,
        "metrics": magg,
    }


def run_repeated(setup: Setup, workload: dict, repeat: int = 1) -> dict:
    """Run (setup, workload) `repeat` times; write per-rep run.json + aggregate.json."""
    name = workload["name"]
    base = RESULTS / name / setup.id
    base.mkdir(parents=True, exist_ok=True)
    recs = []
    for k in range(repeat):
        outdir = base if repeat == 1 else base / f"rep-{k}"
        if repeat > 1:
            print(f">> [{setup.id}] {name} repeat {k + 1}/{repeat}")
        recs.append(run_one(setup, workload, outdir))
    agg = aggregate_records(setup, workload, recs)
    (base / "aggregate.json").write_text(json.dumps(agg, indent=2))
    return agg


def extract_metrics(text: str, meta: dict) -> dict:
    out = {}
    for m in meta.get("metrics", []):
        # Take the last match. The QEMU driver types run.sh into the guest
        # console before the shell runs it, so an earlier match can be the
        # echoed script source rather than its output.
        rx = None
        for rx in re.finditer(m["regex"], text):
            pass
        if rx:
            grp = m.get("group", 0)
            out[m["name"]] = rx.group(grp) if grp else True
        else:
            out[m["name"]] = None
    return out


def mark_unsupported_pmu(metrics: dict) -> dict:
    """Replace PMU events that read exactly 0 by None.

    The kernel's PMUv3 driver does not check a raw event against PMCEID, so
    perf_event_open succeeds for an event the platform does not implement and
    the counter then stays at 0. QEMU implements only SW_INCR, INST_RETIRED and
    CPU_CYCLES, and gem5's TimingSimpleCPU has no branch predictor. Such a 0
    means "not measurable here", not "no events".

    The rule is the same on every platform: an event that reads exactly zero
    over a workload that retired millions of instructions is treated as an
    unimplemented counter.
    """
    cyc, ins = metrics.get("pmu_cycles"), metrics.get("pmu_instructions")

    def _num(v):
        try:
            return float(v)
        except (TypeError, ValueError):
            return None

    # Only when the run did substantial work, so that a very small workload is
    # not mislabelled.
    busy = max(_num(cyc) or 0, _num(ins) or 0)
    if busy < 1e6:
        return metrics
    absent = []
    for key, val in list(metrics.items()):
        if not key.startswith("pmu_") or key in ("pmu_available", "pmu_cycles"):
            continue
        n = _num(val)
        if n is not None and n == 0:
            metrics[key] = None
            absent.append(key.replace("pmu_", ""))
    if absent:
        metrics["pmu_unsupported"] = ",".join(sorted(absent))
    return metrics


_PMU_DEAD_VALUE = 2**31 - 1


def mark_dead_pmu(metrics: dict) -> dict:
    """Void a PMU whose events all read 2^31-1 (2147483647).

    A core with no PMU behind its registers (gem5 O3 cores without
    GEM5_O3_PMU) ignores writes and reads 0. The guest kernel probed the PMU on
    the boot cores, so perf_event_open still succeeds; Linux primes a counting
    event at -(2^31-1) and the update then computes
    (0 - 0x80000001) & 0xFFFFFFFF = 0x7FFFFFFF for every event. The value is
    not zero, so mark_unsupported_pmu does not catch it.
    """
    skip = ("pmu_available", "pmu_unsupported", "pmu_dead")
    vals = [v for k, v in metrics.items()
            if k.startswith("pmu_") and k not in skip and v is not None]
    if len(vals) < 2 or any(str(v) != str(_PMU_DEAD_VALUE) for v in vals):
        return metrics
    for k in list(metrics):
        if k.startswith("pmu_") and k not in skip:
            metrics[k] = None
    metrics["pmu_available"] = "0"
    metrics["pmu_dead"] = "all events = 2^31-1 (no PMU behind the registers)"
    return metrics


def gem5_stats(m5out: Path) -> dict:
    """Read gem5's own model counters from stats.txt.

    * The last dump block is used: gem5 appends one block per dump, and the
      last one covers the measured region.
    * Per-core counters are summed over the active cores (numCycles > 0), since
      the workload is not pinned to a core. A counter that no active core
      reports is None ("not modelled"); the idle O3 cores carry branch
      predictor statistics that are all zero and must not be read as a count.
    * Cycles are simTicks / clk_domain.clock. numCycles is elapsed time, about
      the same on every core, so its sum is not a cycle count.
    * Instructions are `commitStats0.numInsts`; the L1 TLB events map to
      `mmu.dtb.misses` / `mmu.itb.misses`.
    """
    stats = m5out / "stats.txt"
    if not stats.is_file() or stats.stat().st_size == 0:
        return {"gem5.stats": None}

    core_map = {
        "gem5.instructions":   "commitStats0.numInsts",
        "gem5.l1d_refill":     "dcache.demandMisses::total",
        "gem5.l1i_refill":     "icache.demandMisses::total",
        "gem5.l1d_tlb_refill": "mmu.dtb.misses",
        "gem5.l1i_tlb_refill": "mmu.itb.misses",
        "gem5.br_mis_pred":    "branchPred.condIncorrect",
    }
    cluster_map = {
        "gem5.l2d_refill":  "l2.demandMisses::total",
        "gem5.l2_accesses": "l2.overallAccesses::total",
    }
    globals_wanted = ("simSeconds", "simTicks", "simInsts", "hostSeconds")

    core_re = re.compile(r"^system\.(?:cpu_cluster\d+\.)?cpus?\d*\.(.+)$")
    blocks: list[dict] = []
    cur: dict | None = None
    for line in stats.read_text(errors="replace").splitlines():
        if "Begin Simulation Statistics" in line:
            cur = {"cores": {}, "cluster": {}, "glob": {}, "clk": None,
                   "complete": False}
            blocks.append(cur)
            continue
        if cur is None:
            continue
        if "End Simulation Statistics" in line:
            cur["complete"] = True
            continue
        parts = line.split()
        if len(parts) < 2:
            continue
        key, raw = parts[0], parts[1]
        try:
            val = float(raw)
        except ValueError:
            continue
        if key in globals_wanted:
            cur["glob"][key] = val
        if key.endswith("cpu_cluster0.clk_domain.clock"):
            cur["clk"] = val
        m = core_re.match(key)
        if m:
            rest = m.group(1)
            core = key[: -(len(rest) + 1)]
            if rest == "numCycles" or rest in core_map.values():
                cur["cores"].setdefault(core, {})[rest] = val
        for suffix in cluster_map.values():
            if key.endswith("." + suffix) and ".cpus" not in key:
                cur["cluster"][suffix] = cur["cluster"].get(suffix, 0.0) + val

    if not blocks:
        return {"gem5.stats": None}
    b = blocks[-1]                      # the measured region
    # A block without its End marker was cut off when gem5 was killed during
    # the dump. Its sums would undercount, and an earlier complete block covers
    # another region, so neither is reported.
    if not b["complete"]:
        return {"gem5.stats": "truncated", "gem5.blocks": len(blocks)}
    active = {c: v for c, v in b["cores"].items() if v.get("numCycles", 0) > 0}

    out: dict = {"gem5.stats": "ok", "gem5.blocks": len(blocks),
                 "gem5.cores_active": len(active)}
    for canon, suffix in core_map.items():
        vals = [v[suffix] for v in active.values() if suffix in v]
        out[canon] = sum(vals) if vals else None
    for canon, suffix in cluster_map.items():
        out[canon] = b["cluster"].get(suffix)
    for g in globals_wanted:
        out[f"gem5.{g}"] = b["glob"].get(g)
    ticks, clk = b["glob"].get("simTicks"), b["clk"]
    out["gem5.cycles"] = (ticks / clk) if (ticks and clk) else None
    return out


# --------------------------------------------------------------------------- #
# CLI
# --------------------------------------------------------------------------- #
def cmd_list(_args):
    setups = load_setups()
    print(f"{'SETUP':30} {'ENGINE':8} {'FIDELITY':24} {'STATUS':8} SUMMARY")
    for s in setups.values():
        print(f"{s.id:30} {s.engine:8} {s.fidelity:24.24} {s.status:8} {s.summary}")


def discover_workloads() -> list[str]:
    """Every workload directory that has a run.sh, sorted."""
    wdir = ROOT / "workloads"
    return sorted(d.name for d in wdir.iterdir()
                  if d.is_dir() and (d / "run.sh").is_file())


def _delivers_guest_binaries(setup: Setup) -> bool:
    """Whether this setup can put extra binaries (receivers, pmustat) in the guest.

    QEMU gets them through its rootfs (sim_env/scripts/covert-rootfs.sh), a
    board by scp, and gem5 only on the checkpoint path, whose rootfs contains
    them. A gem5 cold boot delivers run.sh alone.
    """
    if setup.engine in ("qemu", "hardware"):
        return True
    return bool(setup.raw.get("gem5_restore"))


def _in_container() -> bool:
    """Are we inside the dev container? (ASILOMAR_IN_CONTAINER overrides.)"""
    env = os.environ.get("ASILOMAR_IN_CONTAINER")
    if env is not None:
        return env not in ("", "0", "no")
    return Path("/.dockerenv").exists()


def _wrong_host(setup: Setup) -> str:
    """Why this setup cannot run here, or '' if it can.

    The simulators need expect, QEMU and gem5, which are in the dev container;
    the boards need the network route and ssh/sshpass, which are on the host.
    """
    inc = _in_container()
    if setup.engine == "hardware" and inc:
        return "hardware engine must run from the host (make bench-board)"
    if setup.engine in ("qemu", "gem5") and not inc:
        return "sim engine needs the dev container (make bench-suite)"
    return ""


def applicability(setup: Setup, workload: dict,
                  include_heavy: bool = True,
                  check_host: bool = True) -> tuple[bool, str]:
    """Whether this (setup, workload) pair should run: (ok, reason if not).

    The matrix is sparse by construction; pairs that cannot give a result are
    filtered here instead of producing rc=127 rows.
    """
    meta = workload.get("meta", {})
    name = workload["name"]
    if setup.status != "ready":
        return False, f"setup status={setup.status}"
    if meta.get("heavy") and not include_heavy:
        return False, "workload marked heavy (--include-heavy to run)"
    # `coverage` passes check_host=False to show the whole matrix from either
    # side of the container boundary.
    if check_host:
        wrong = _wrong_host(setup)
        if wrong:
            return False, wrong
    engines = meta.get("engines")
    if engines and setup.engine not in engines:
        return False, f"workload is {'/'.join(engines)}-only"
    only = meta.get("only_setups")
    if only and setup.id not in only:
        return False, f"workload is specific to {'/'.join(only)}"
    if meta.get("requires_guest_bin") and not _delivers_guest_binaries(setup):
        return False, "setup cannot deliver guest binaries (gem5 cold-boot)"
    # A workload whose instrument is the guest PMU, with no timing fallback,
    # has no answer on a gem5 setup without a PMU node. QEMU and the boards
    # always expose a PMU interface, whether or not its events count.
    if (meta.get("requires_guest_pmu") and setup.engine == "gem5"
            and not setup.raw.get("with_pmu")):
        return False, "workload needs the guest PMU; this gem5 setup boots without one"
    # `needs_tee` in meta.toml is documentation: every setup boots OP-TEE.
    return True, ""


def _has_result(setup: Setup, workload: dict) -> bool:
    d = RESULTS / workload["name"] / setup.id
    return (d / "aggregate.json").is_file() or (d / "run.json").is_file()


def _select_setups(setups: dict, args) -> list:
    """Resolve the target setups from --setups (csv / all / all-ready), or the
    run-command's --setup / --all pair."""
    val = getattr(args, "setups", None)
    if val:
        if val in ("all-ready", "ready"):
            return [s for s in setups.values() if s.status == "ready"]
        if val == "all":
            return list(setups.values())
        out = []
        for i in (x.strip() for x in val.split(",") if x.strip()):
            if i not in setups:
                sys.exit(f"unknown setup '{i}' (see: bench.py list)")
            out.append(setups[i])
        return out
    if getattr(args, "all", False):
        if getattr(args, "include_planned", False):
            return list(setups.values())
        return [s for s in setups.values() if s.status == "ready"]
    setup = getattr(args, "setup", None)
    if not setup or setup not in setups:
        sys.exit(f"unknown setup '{setup}' (see: bench.py list)")
    return [setups[setup]]


def cmd_run(args):
    for kv in getattr(args, "guest_env", []) or []:
        if "=" not in kv:
            sys.exit(f"--guest-env expects K=V, got {kv!r}")
        k, v = kv.split("=", 1)
        _GUEST_ENV_OVERRIDE[k] = v
    if _GUEST_ENV_OVERRIDE:
        print(">> guest-env override: "
              + " ".join(f"{k}={v}" for k, v in _GUEST_ENV_OVERRIDE.items()))
    setups = load_setups()
    workload = load_workload(args.workload)
    targets = _select_setups(setups, args)
    repeat = max(1, int(getattr(args, "repeat", 1) or 1))

    records = []
    for s in targets:
        try:
            ensure_prereqs(s, workload)
            records.append(run_repeated(s, workload, repeat))
        except SystemExit as e:
            print(f"!! [{s.id}] skipped: {e}", file=sys.stderr)
            records.append({"setup": s.id, "ok": False, "error": str(e),
                            "workload": workload["name"]})

    print_matrix(records)
    n_ok = sum(1 for r in records if r.get("ok"))
    sys.exit(0 if n_ok == len(records) else 1)


def cmd_suite(args):
    """Run a set of workloads on a set of setups, then write the tables."""
    setups = load_setups()
    targets = _select_setups(setups, args)
    if args.workloads.strip() in ("all", "*"):
        wnames = discover_workloads()
    else:
        wnames = [w.strip() for w in args.workloads.split(",") if w.strip()]
    repeat = max(1, int(args.repeat or 1))
    skip_existing = bool(getattr(args, "skip_existing", False))
    include_heavy = bool(getattr(args, "include_heavy", False))
    tmo = getattr(args, "timeout_minutes", None)
    if tmo:
        os.environ["BENCH_TIMEOUT_OVERRIDE"] = str(int(tmo) * 60)

    # Build the plan first: --dry-run prints it, and the pairs that do not
    # apply or are already done are reported once.
    plan, skipped = [], []
    for wname in wnames:
        workload = load_workload(wname)
        for st in targets:
            ok, why = applicability(st, workload, include_heavy)
            if not ok:
                skipped.append((wname, st.id, why))
            elif skip_existing and _has_result(st, workload):
                skipped.append((wname, st.id, "already has results (--force to redo)"))
            else:
                plan.append((workload, st))

    print(f"\n===== suite plan: {len(plan)} run(s) x{repeat}, "
          f"{len(skipped)} skipped =====")
    for wname, sid, why in skipped:
        print(f"   skip  {wname:16s} {sid:32s} {why}")
    for workload, st in plan:
        print(f"   run   {workload['name']:16s} {st.id}")
    if getattr(args, "dry_run", False):
        print("\n(dry run — nothing executed)")
        return

    for workload, st in plan:
        print(f"\n########## {workload['name']} on {st.id} x{repeat} ##########")
        try:
            ensure_prereqs(st, workload)
            run_repeated(st, workload, repeat)
        except SystemExit as e:
            print(f"!! [{st.id}] skipped: {e}", file=sys.stderr)
        except Exception as e:                      # keep the sweep going
            print(f"!! [{st.id}] {workload['name']} failed: {e}", file=sys.stderr)
    cmd_table(args)


def cmd_coverage(args):
    """Print which (workload, setup) cells have results, and why the rest do not.

    'n=N' is the repeat count behind an aggregate; '.' means applicable but not
    yet run; '-' means the pair is inapplicable (reason legend below).
    """
    setups = load_setups()
    targets = _select_setups(setups, args)
    names = discover_workloads()
    loaded = {n: load_workload(n) for n in names}
    w = max(len(n) for n in names) + 2

    print(f"{'setup':34s}" + "".join(f"{n:>{w}s}" for n in names))
    reasons: dict[str, str] = {}
    for st in targets:
        cells = []
        for n in names:
            ok, why = applicability(st, loaded[n], include_heavy=True,
                                    check_host=False)
            if not ok:
                reasons.setdefault(why, why)
                cells.append("-")
                continue
            d = RESULTS / n / st.id
            agg = d / "aggregate.json"
            # A failed or timed-out run leaves a run.json too, so the cell is
            # decided by its ok/driver_rc fields, not by the file's existence.
            rj = d / "run.json"
            failed = False
            rc = None
            if rj.is_file():
                try:
                    r = json.load(open(rj))
                    failed = (r.get("ok") is False)
                    rc = r.get("driver_rc")
                except Exception:
                    pass
            if agg.is_file():
                try:
                    m = json.load(open(agg))
                    m = m.get("metrics", m)
                    rep = next((v["n"] for v in m.values()
                                if isinstance(v, dict) and "n" in v), None)
                except Exception:
                    rep = None
                if failed:
                    cells.append("T!" if rc == 124 else "F!")
                else:
                    cells.append(f"n={rep}" if rep else "OK")
            elif rj.is_file():
                cells.append(("T!" if rc == 124 else "F!") if failed else "OK")
            else:
                cells.append(".")
        print(f"{st.id:34s}" + "".join(f"{c:>{w}s}" for c in cells))
    print("\nlegend: n=N aggregate over N runs | OK single run | "
          "T! ran but TIMED OUT (rc=124) | F! ran but FAILED (rc!=0) | "
          ". applicable, not run | - not applicable")
    for why in sorted(reasons):
        print(f"        - {why}")


def cmd_report(_args):
    print_matrix(_load_records())


def cmd_table(_args):
    bykey = _load_aggregates()
    if not bykey:
        sys.exit("no aggregate.json yet — run: bench.py suite --workloads ... ")
    _write_covert_table(bykey)
    _write_flushreload_table(bykey)
    _write_xtest_table(bykey)
    # The remaining tables also accept single runs (run.json).
    allk = _all_records_bykey()
    _write_cachecurve_table(allk)
    _write_evictreload_table(allk)
    _write_spectre_table(allk)
    _write_shmline_table(allk)
    _write_silicon_spread_table(allk)


# --------------------------------------------------------------------------- #
# Result loading + rendering
# --------------------------------------------------------------------------- #
def _load_aggregates() -> dict:
    """(workload, setup) -> aggregate dict, from <results>/*/*/aggregate.json."""
    out = {}
    for aj in RESULTS.glob("*/*/aggregate.json"):
        try:
            rec = json.loads(aj.read_text())
        except json.JSONDecodeError:
            continue
        out[(rec.get("workload"), rec.get("setup"))] = rec
    return out


def _load_records() -> list:
    """All results for the matrix: aggregate.json where present, else run.json."""
    bykey = _load_aggregates()
    records = list(bykey.values())
    for rj in RESULTS.glob("*/*/run.json"):
        rec = json.loads(rj.read_text())
        if (rec.get("workload"), rec.get("setup")) not in bykey:
            records.append(rec)
    if not records:
        sys.exit("no results yet — run: bench.py run --all --workload hello-tee")
    return records


def _fmt_metric(v) -> str:
    """Render a metric for the matrix: scalar (run.json) or {mean,sd} aggregate."""
    if isinstance(v, dict):
        if v.get("n"):
            m = v["mean"]
            return (f"{m:.4g}±{v['sd']:.2g}"
                    if (v["n"] > 1 and v.get("sd")) else f"{m:.4g}")
        return str(v.get("raw"))
    return str(v)


def print_matrix(records):
    print("\n=== benchmark matrix ===")
    hdr = f"{'SETUP':30} {'WORKLOAD':15} {'OK':4} {'WALL(s)':9} METRICS"
    print(hdr)
    print("-" * len(hdr))
    for r in sorted(records, key=lambda x: (x.get("workload", ""), x.get("setup", ""))):
        ok = "yes" if r.get("ok") else "NO"
        wall = r.get("wall_seconds", r.get("wall_seconds_mean", "-"))
        met = r.get("metrics", {})
        met_s = (" ".join(f"{k}={_fmt_metric(v)}" for k, v in met.items())
                 if met else r.get("error", ""))
        print(f"{r.get('setup',''):30} {r.get('workload','-'):15} {ok:4} "
              f"{str(wall):9} {met_s}")


# --------------------------------------------------------------------------- #
# Comparison tables (markdown + CSV)
# --------------------------------------------------------------------------- #
TABLES = RESULTS / "tables"


def _fid_rank(fid: str) -> int:
    """Sort order of the tables: functional, timing, cycle-accurate, silicon."""
    f = (fid or "").lower()
    if "silicon" in f or "hardware" in f:
        return 3
    if "cycle" in f:
        return 2
    if "timing" in f:
        return 1
    return 0


def _mean(agg: dict, key: str):
    m = (agg.get("metrics") or {}).get(key)
    return m["mean"] if isinstance(m, dict) and m.get("n") else None


def _disp(agg: dict, key: str, fmt: str = "{:.3g}") -> str:
    m = (agg.get("metrics") or {}).get(key)
    if not isinstance(m, dict):
        return "-"
    if m.get("n"):
        s = fmt.format(m["mean"])
        if m["n"] > 1 and m.get("sd"):
            s += "±" + f"{m['sd']:.2g}"
        return s
    return str(m.get("raw")) if m.get("raw") is not None else "-"


def _emit_table(name: str, title: str, headers: list, rows: list) -> None:
    import csv
    TABLES.mkdir(parents=True, exist_ok=True)
    with open(TABLES / f"{name}.csv", "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(headers)
        w.writerows(rows)
    md = [f"# {title}", "",
          "| " + " | ".join(headers) + " |",
          "|" + "|".join("---" for _ in headers) + "|"]
    md += ["| " + " | ".join(str(c) for c in row) + " |" for row in rows]
    body = "\n".join(md) + "\n"
    (TABLES / f"{name}.md").write_text(body)
    print(f"\n>> benchmark/results/bench/tables/{name}.md  (+ .csv, {len(rows)} rows)\n")
    print(body)


def _reference(bykey: dict, workload: str, flag: str):
    """The silicon aggregate for `workload` on the setup flagged `flag` in setups.toml."""
    setups = load_setups()
    ref = next((sid for sid, st in setups.items() if st.raw.get(flag)), None)
    return bykey.get((workload, ref)) if ref else None


def _ground_truth(bykey: dict, workload: str):
    """The board row behind the "vs_rpi" delta columns.

    The setup flagged `ground_truth = true` in setups.toml (the Raspberry Pi 3),
    else any silicon row. The flag only selects the reference of these columns;
    the paper compares against the band of all boards (_silicon_band).
    """
    agg = _reference(bykey, workload, "ground_truth")
    if agg:
        return agg
    return next((agg for (wl, sid), agg in bykey.items()
                 if wl == workload and _fid_rank(agg.get("fidelity")) == 3), None)


def _fidelity_reference(bykey: dict, workload: str):
    """The board row behind the "vs_imx" delta columns.

    The setup flagged `fidelity_reference = true` (the i.MX 8M Mini) runs an
    OP-TEE build of the same lineage as the simulated guest, so a delta against
    it does not mix simulator error with a software-stack difference.
    """
    return _reference(bykey, workload, "fidelity_reference")


def _derived(agg: dict, name: str):
    """Metrics computed from stored ones.

    `@ns_per_iter` converts the tee-timing slope from architectural timer ticks
    to nanoseconds; the timer frequency (CNTFRQ) differs by two orders of
    magnitude across platforms.
    """
    if name == "@ns_per_iter":
        slope, frq = _val(agg, "slope_ticks_per_iter"), _val(agg, "cntfrq_hz")
        try:
            return float(slope) / float(frq) * 1e9
        except (TypeError, ValueError, ZeroDivisionError):
            return None
    return None


def _silicon_band(bykey: dict, workload: str, metric: str) -> dict | None:
    """The values of `metric` on every board, as a band.

    A simulator is compared with the range the boards span, not with one of
    them: inside the band it is as close to hardware as the boards are to each
    other. No board is the reference.
    """
    vals = {}
    for (wl, sid), agg in bykey.items():
        if wl != workload or _fid_rank(agg.get("fidelity")) != 3:
            continue
        v = _derived(agg, metric) if metric.startswith("@") else _val(agg, metric)
        try:
            vals[sid] = float(v)
        except (TypeError, ValueError):
            continue
    if not vals:
        return None
    xs = sorted(vals.values())
    n = len(xs)
    mean = sum(xs) / n
    sd = (sum((x - mean) ** 2 for x in xs) / (n - 1)) ** 0.5 if n > 1 else 0.0
    return {"lo": xs[0], "hi": xs[-1], "mean": mean, "sd": sd,
            "n": n, "per_board": vals}


def _band_pos(val, band: dict | None) -> tuple[str, str]:
    """(band string, position of `val` relative to it).

    The position is "in" inside the band, else the signed distance to the
    nearest edge.
    """
    if not band:
        return "-", "-"
    b = f"{band['lo']:.4g}-{band['hi']:.4g}" if band["n"] > 1 else f"{band['lo']:.4g}"
    try:
        v = float(val)
    except (TypeError, ValueError):
        return b, "-"
    if band["lo"] <= v <= band["hi"]:
        return b, "in"
    d = v - band["hi"] if v > band["hi"] else v - band["lo"]
    return b, f"{d:+.3g}"


def _dead_counter(agg: dict) -> bool:
    """True when the refill counter of a row read nothing.

    Both class means at exactly 0.0, with zero variance, is a dead instrument
    (no PMU, or an event that is not counted), not a null channel. Its
    accuracy, near 50 %, must not be reported as "no channel".
    """
    m0, m1 = _val(agg, "refill_mean0"), _val(agg, "refill_mean1")
    try:
        return float(m0) == 0.0 and float(m1) == 0.0
    except (TypeError, ValueError):
        return False


def _delta(val, ref, fmt: str) -> str:
    return fmt.format(val - ref) if (val is not None and ref is not None) else "-"


def _write_covert_table(bykey: dict) -> None:
    """Prime+Count (covert-channel): refill-meter accuracy per setup."""
    entries = [(sid, agg) for (wl, sid), agg in bykey.items() if wl == "covert-channel"]
    if not entries:
        return
    gt = _ground_truth(bykey, "covert-channel")
    gt_acc = _mean(gt, "refill_heldout_acc") if gt else None
    gt_d = _mean(gt, "refill_cohens_d") if gt else None
    fr = _fidelity_reference(bykey, "covert-channel")
    fr_acc = _mean(fr, "refill_heldout_acc") if fr else None
    fr_d = _mean(fr, "refill_cohens_d") if fr else None

    headers = ["setup", "engine", "fidelity", "pmu", "cohens_d",
               "acc_%", "throughput_bps", "wall_s", "Δacc_vs_rpi", "Δd_vs_rpi",
               "Δacc_vs_imx", "Δd_vs_imx"]
    rows = []
    for sid, agg in entries:
        acc, d = _mean(agg, "refill_heldout_acc"), _mean(agg, "refill_cohens_d")
        dacc, dd = _delta(acc, gt_acc, "{:+.1f}"), _delta(d, gt_d, "{:+.2f}")
        facc, fd = _delta(acc, fr_acc, "{:+.1f}"), _delta(d, fr_d, "{:+.2f}")
        if _dead_counter(agg):
            # No accuracy is printed for a dead counter; see _dead_counter().
            rows.append([sid, agg.get("engine", "-"),
                         agg.get("fidelity", "-"), "-", "DEAD-COUNTER",
                         "VOID", "-", _wall(agg), "-", "-", "-", "-"])
            continue
        rows.append([
            sid, agg.get("engine", "-"), agg.get("fidelity", "-"),
            _disp(agg, "pmu_available", "{:.0f}"),
            _disp(agg, "refill_cohens_d", "{:.2f}"),
            _disp(agg, "refill_heldout_acc", "{:.1f}"),
            _disp(agg, "throughput_bps", "{:.0f}"),
            (f"{agg.get('wall_seconds_mean'):.0f}"
             if isinstance(agg.get("wall_seconds_mean"), (int, float)) else "-"),
            dacc, dd, facc, fd,
        ])
    rows.sort(key=lambda r: (_fid_rank(r[2]), r[0]))
    _emit_table("covert-fidelity",
                "Covert-channel fidelity — Prime+Count accuracy across simulators vs A53 silicon",
                headers, rows)


def _write_flushreload_table(bykey: dict) -> None:
    """Flush+Reload (single-line channel, timing-based, no TEE).

    `flush_works` is the gate of the row: where the flushed and the resident
    probes cannot be told apart, the accuracy beside it carries no meaning.
    """
    entries = [(sid, agg) for (wl, sid), agg in bykey.items() if wl == "flush-reload"]
    if not entries:
        return
    gt = _ground_truth(bykey, "flush-reload")
    gt_acc = _mean(gt, "time_heldout_acc") if gt else None
    fr = _fidelity_reference(bykey, "flush-reload")
    fr_acc = _mean(fr, "time_heldout_acc") if fr else None

    headers = ["setup", "engine", "fidelity", "flush_works", "t_hit", "t_miss",
               "time_d", "acc_%", "cycle_d", "wall_s", "Δacc_vs_rpi",
               "Δacc_vs_imx"]
    rows = []
    for sid, agg in entries:
        acc = _mean(agg, "time_heldout_acc")
        dacc, facc = _delta(acc, gt_acc, "{:+.1f}"), _delta(acc, fr_acc, "{:+.1f}")
        rows.append([
            sid, agg.get("engine", "-"), agg.get("fidelity", "-"),
            _disp(agg, "flush_works", "{:.0f}"),
            _disp(agg, "t_hit", "{:.1f}"),
            _disp(agg, "t_miss", "{:.1f}"),
            _disp(agg, "time_cohens_d", "{:.2f}"),
            _disp(agg, "time_heldout_acc", "{:.1f}"),
            _disp(agg, "cycle_cohens_d", "{:.2f}"),
            (f"{agg.get('wall_seconds_mean'):.0f}"
             if isinstance(agg.get("wall_seconds_mean"), (int, float)) else "-"),
            dacc, facc,
        ])
    rows.sort(key=lambda r: (_fid_rank(r[2]), r[0]))
    _emit_table("flushreload-fidelity",
                "Flush+Reload fidelity — single-line cache channel across simulators vs A53 silicon",
                headers, rows)


def _write_xtest_table(bykey: dict) -> None:
    entries = [(sid, agg) for (wl, sid), agg in bykey.items() if wl == "xtest"]
    if not entries:
        return
    headers = ["setup", "engine", "fidelity", "xtest", "pmu", "cycles",
               "instructions", "IPC", "L1D_ref", "L1I_ref", "L2D_ref",
               "br_mispred", "L1D_TLB_ref", "wall_s"]
    rows = []
    for sid, agg in entries:
        sub, fail = _mean(agg, "xtest_subtests"), _mean(agg, "xtest_failed")
        if sub is None:
            xt = "incomplete" if not agg.get("ok") else "n/a"
        else:
            passed = int(sub - (fail or 0))
            xt = f"{passed}/{int(sub)}" + (f" ({int(fail)} fail)" if fail else "")
        cyc, ins = _mean(agg, "pmu_cycles"), _mean(agg, "pmu_instructions")
        ipc = f"{ins / cyc:.2f}" if (cyc and ins) else "-"
        rows.append([
            sid, agg.get("engine", "-"), agg.get("fidelity", "-"), xt,
            _disp(agg, "pmu_available", "{:.0f}"),
            _disp(agg, "pmu_cycles", "{:.0f}"),
            _disp(agg, "pmu_instructions", "{:.0f}"), ipc,
            _disp(agg, "pmu_l1d_refill", "{:.0f}"),
            _disp(agg, "pmu_l1i_refill", "{:.0f}"),
            _disp(agg, "pmu_l2d_refill", "{:.0f}"),
            _disp(agg, "pmu_br_mis_pred", "{:.0f}"),
            _disp(agg, "pmu_l1d_tlb_refill", "{:.0f}"),
            (f"{agg.get('wall_seconds_mean'):.0f}"
             if isinstance(agg.get("wall_seconds_mean"), (int, float)) else "-"),
        ])
    rows.sort(key=lambda r: (_fid_rank(r[2]), r[0]))
    _emit_table("xtest-pmu",
                "xtest PMU profile — hardware counters across simulators vs A53 silicon",
                headers, rows)


# --------------------------------------------------------------------------- #
# Tables that accept single runs.
#
# The tables above read aggregate.json (`suite`, or `run --repeat`). The ones
# below also read run.json: _all_records_bykey() merges both, aggregate.json
# first, and _val/_dispv read a metric from either shape.
# --------------------------------------------------------------------------- #
def _all_records_bykey() -> dict:
    """(workload, setup) -> record; aggregate.json preferred, else run.json."""
    out = {}
    for aj in RESULTS.glob("*/*/aggregate.json"):
        try:
            r = json.loads(aj.read_text())
        except json.JSONDecodeError:
            continue
        out[(r.get("workload"), r.get("setup"))] = r
    for rj in RESULTS.glob("*/*/run.json"):
        try:
            r = json.loads(rj.read_text())
        except json.JSONDecodeError:
            continue
        out.setdefault((r.get("workload"), r.get("setup")), r)
    return out


def _val(rec: dict, key: str):
    """Scalar value of a metric from either an aggregate or a run.json record."""
    m = (rec.get("metrics") or {}).get(key)
    if isinstance(m, dict):
        return m["mean"] if m.get("n") else m.get("raw")
    return m


def _dispv(rec: dict, key: str, fmt: str = "{:.3g}") -> str:
    v = _val(rec, key)
    if v is None:
        return "-"
    try:
        return fmt.format(float(v))
    except (ValueError, TypeError):
        return str(v)


def _wall(rec: dict) -> str:
    w = rec.get("wall_seconds_mean", rec.get("wall_seconds"))
    return f"{w:.0f}" if isinstance(w, (int, float)) else "-"


def _write_cachecurve_table(byk: dict) -> None:
    """cache-curve: is the memory hierarchy visible in guest timing? (no TEE)."""
    entries = [(sid, r) for (wl, sid), r in byk.items() if wl == "cache-curve"]
    if not entries:
        return
    headers = ["setup", "engine", "fidelity", "dense_visible", "dense_ratio",
               "paged_visible", "paged_ratio", "wall_s"]
    rows = []
    for sid, r in entries:
        rows.append([
            sid, r.get("engine", "-"), r.get("fidelity", "-"),
            _dispv(r, "dense_hierarchy_visible", "{:.0f}"),
            _dispv(r, "dense_ratio", "{:.2f}"),
            _dispv(r, "paged_hierarchy_visible", "{:.0f}"),
            _dispv(r, "paged_ratio", "{:.2f}"),
            _wall(r),
        ])
    rows.sort(key=lambda r: (_fid_rank(r[2]), r[0]))
    _emit_table("cache-curve",
                "Cache-hierarchy visibility — pointer-chase staircase across simulators vs A53 silicon",
                headers, rows)


def _write_evictreload_table(byk: dict) -> None:
    """Evict+Reload single-line channel.

    `evict_works` is the gate of the row: an accuracy beside evict_works=0 is
    not a channel. Each row records the stride it was taken at.
    """
    entries = [(wl, sid, r) for (wl, sid), r in byk.items()
               if wl == "evict-reload"]
    if not entries:
        return
    headers = ["setup", "engine", "fidelity", "stride_B", "evict_works",
               "t_hit", "t_miss", "time_d", "acc_%", "wall_s"]
    rows = []
    for wl, sid, r in entries:
        rows.append([
            sid, r.get("engine", "-"), r.get("fidelity", "-"),
            _dispv(r, "stride", "{:.0f}"),
            _dispv(r, "evict_works", "{:.0f}"),
            _dispv(r, "t_hit", "{:.1f}"),
            _dispv(r, "t_miss", "{:.1f}"),
            _dispv(r, "time_cohens_d", "{:.2f}"),
            _dispv(r, "time_heldout_acc", "{:.1f}"),
            _wall(r),
        ])
    def _stride(r):
        try:
            return int(r[3])
        except (ValueError, TypeError):
            return 0
    rows.sort(key=lambda r: (_fid_rank(r[2]), r[0], _stride(r)))
    _emit_table("evict-reload-fidelity",
                "Evict+Reload single-line channel across simulators vs A53 silicon",
                headers, rows)


def _write_spectre_table(byk: dict) -> None:
    """spectre-v1: transient read-out leak. `verdict` is the gate:
    LEAK_REPRODUCED / NO_TRANSIENT_LEAK / UNANSWERABLE (no cache read-out)."""
    entries = [(sid, r) for (wl, sid), r in byk.items() if wl == "spectre-v1"]
    if not entries:
        return
    headers = ["setup", "engine", "fidelity", "readout_works", "recovery_acc",
               "bytes_recovered", "t_touched", "t_untouched", "verdict", "wall_s"]
    rows = []
    for sid, r in entries:
        rows.append([
            sid, r.get("engine", "-"), r.get("fidelity", "-"),
            _dispv(r, "readout_works", "{:.0f}"),
            _dispv(r, "recovery_acc", "{:.1f}"),
            _dispv(r, "bytes_recovered", "{:.0f}"),
            _dispv(r, "t_touched", "{:.2f}"),
            _dispv(r, "t_untouched", "{:.2f}"),
            _dispv(r, "verdict"),
            _wall(r),
        ])
    rows.sort(key=lambda r: (_fid_rank(r[2]), r[0]))
    _emit_table("spectre-v1-fidelity",
                "Spectre v1 transient leak across simulators vs A53/A76 silicon",
                headers, rows)


def _write_shmline_table(byk: dict) -> None:
    """covert-shmline: the shared-line residency channel.

    The row is valid only if both control gates are near 50 %: an invoke
    perturbs the cache globally, which alone could look like a signal. The
    verdict column is computed from the gates, and a row without them reads
    GATES_MISSING.
    """
    entries = [(sid, r) for (wl, sid), r in byk.items() if wl == "covert-shmline"]
    if not entries:
        return

    def _num(rec, key):
        v = _val(rec, key)
        try:
            return float(v)
        except (TypeError, ValueError):
            return None

    headers = ["setup", "engine", "fidelity", "acc_%", "cohens_d",
               "t_touched", "t_untouched", "gate_outside_%", "gate_noinvoke_%",
               "verdict", "wall_s"]
    rows = []
    for sid, r in entries:
        acc = _num(r, "time_heldout_acc")
        g_out, g_ni = _num(r, "ctrl_outside_acc"), _num(r, "ctrl_noinvoke_acc")
        if g_out is None or g_ni is None:
            verdict = "GATES_MISSING"
        elif max(abs(g_out - 50.0), abs(g_ni - 50.0)) > 15.0:
            verdict = "VOID_GATE_FAILED"
        elif acc is None:
            verdict = "-"
        elif acc >= 70.0:
            verdict = "CHANNEL"
        else:
            verdict = "NO_CHANNEL"
        rows.append([
            sid, r.get("engine", "-"), r.get("fidelity", "-"),
            _dispv(r, "time_heldout_acc", "{:.1f}"),
            _dispv(r, "time_cohens_d", "{:.2f}"),
            _dispv(r, "t_touched", "{:.2f}"),
            _dispv(r, "t_untouched", "{:.2f}"),
            _dispv(r, "ctrl_outside_acc", "{:.1f}"),
            _dispv(r, "ctrl_noinvoke_acc", "{:.1f}"),
            verdict, _wall(r),
        ])
    rows.sort(key=lambda r: (_fid_rank(r[2]), r[0]))
    _emit_table("shmline-fidelity",
                "Shared-memref residency channel (covert-shmline) — "
                "gates decide whether the accuracy column means anything",
                headers, rows)


def _write_silicon_spread_table(byk: dict) -> None:
    """The spread of the boards per workload, and which simulators fall inside.

    Where the boards disagree widely, a simulator inside the band shows
    little; where they agree closely, it shows more. Both are visible here.
    """
    # (workload, metric, label, format): one headline metric per workload.
    probes = [
        ("covert-channel",  "refill_heldout_acc", "Prime+Count acc %",   "{:.1f}"),
        ("covert-shmline",  "time_heldout_acc",   "shmline acc %",       "{:.1f}"),
        ("flush-reload",    "time_heldout_acc",   "Flush+Reload acc %",  "{:.1f}"),
        ("evict-reload",    "time_heldout_acc",   "Evict+Reload acc %",  "{:.1f}"),
        # ns/iter, not the raw slope: the slope is in timer ticks and CNTFRQ
        # differs across targets. ns/iter still scales with the core clock, so
        # this band mixes microarchitecture with each board's operating point.
        ("tee-timing",      "@ns_per_iter",       "tee-timing ns/iter [clock-dep]", "{:.3f}"),
        ("spectre-v1",      "bytes_recovered",    "Spectre bytes",       "{:.0f}"),
    ]
    headers = ["probe", "silicon boards", "silicon band", "spread", "simulators in band",
               "simulators outside"]
    rows = []
    MIN_BOARDS = 2
    for wl, metric, label, fmt in probes:
        band = _silicon_band(byk, wl, metric)
        if not band:
            continue
        if band["n"] < MIN_BOARDS:
            # One board is a point, not a band: report the gap instead of
            # scoring the simulators against a single board.
            only = ", ".join(f"{sid} {fmt.format(v)}"
                             for sid, v in sorted(band["per_board"].items()))
            rows.append([label, only, f"{band['lo']:.4g}",
                         f"INCOMPLETE — only {band['n']} board",
                         "not assessed", "not assessed"])
            continue
        boards = ", ".join(f"{sid.split('-')[0]} {fmt.format(v)}"
                           for sid, v in sorted(band["per_board"].items()))
        spread = (f"{band['hi'] - band['lo']:.4g}"
                  + (f" ({band['hi']/band['lo']:.2f}x)"
                     if band["lo"] > 0 else ""))
        inb, outb = [], []
        for (w2, sid), agg in sorted(byk.items()):
            if w2 != wl or _fid_rank(agg.get("fidelity")) == 3:
                continue
            raw = _derived(agg, metric) if metric.startswith("@") else _val(agg, metric)
            _, pos = _band_pos(raw, band)
            if pos == "in":
                inb.append(sid)
            elif pos != "-":
                outb.append(f"{sid} ({pos})")
        rows.append([label, boards,
                     f"{band['lo']:.4g}-{band['hi']:.4g}" if band["n"] > 1
                     else f"{band['lo']:.4g}",
                     spread,
                     ", ".join(inb) or "none",
                     ", ".join(outb) or "none"])
    if not rows:
        return
    _emit_table("silicon-spread",
                "How much real silicon disagrees with itself, and which "
                "simulators land inside that band (no board is a reference). "
                "Rows marked [clock-dep] scale with the core clock, so their "
                "band width mixes microarchitecture with each board's current "
                "P-state -- read those as a caution, not as disagreement. A "
                "band whose range contains the null result (e.g. 0 bytes "
                "recovered) is degenerate: being inside it means nothing",
                headers, rows)


def main():
    p = argparse.ArgumentParser(
        description="Run OP-TEE side-channel workloads on QEMU, gem5 and boards")
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("list", help="list registered setups").set_defaults(func=cmd_list)

    pr = sub.add_parser("run", help="run a workload on one/all setups")
    g = pr.add_mutually_exclusive_group(required=True)
    g.add_argument("--setup", help="setup id (see: bench.py list)")
    g.add_argument("--all", action="store_true", help="all setups with status=ready")
    pr.add_argument("--include-planned", action="store_true",
                    help="with --all, also run setups whose status is not ready")
    pr.add_argument("--workload", required=True, help="workload name (workloads/<name>)")
    pr.add_argument("--guest-env", action="append", default=[], metavar="K=V",
                    help="override a guest env var for this run (repeatable); "
                         "wins over the setup's guest_env")
    pr.add_argument("--repeat", type=int, default=1,
                    help="run N times and aggregate (mean±sd) [default 1]")
    pr.set_defaults(func=cmd_run)

    ps = sub.add_parser("suite",
                        help="run workloads x setups (with repeats) then write tables")
    ps.add_argument("--workloads", required=True,
                    help="comma-separated workload names, or 'all' for every "
                         "workloads/*/run.sh")
    ps.add_argument("--setups", default="all-ready",
                    help="comma-separated setup ids, or 'all-ready' / 'all' [default all-ready]")
    ps.add_argument("--repeat", type=int, default=1,
                    help="runs per (setup, workload) [default 1]")
    ps.add_argument("--skip-existing", action="store_true",
                    help="skip (setup, workload) pairs that already have "
                         "results, to fill gaps in the matrix")
    ps.add_argument("--force", dest="skip_existing", action="store_false",
                    help="re-run pairs that already have results (default)")
    ps.add_argument("--include-heavy", action="store_true",
                    help="also run workloads marked heavy=true in meta.toml "
                         "(the full xtest suite: hours on the gem5 setups)")
    ps.add_argument("--timeout-minutes", type=int, default=None,
                    help="cap the workload phase of every run at N minutes "
                         "(only shortens a workload's own timeout). The "
                         "driver's boot timeout comes on top.")
    ps.add_argument("--dry-run", action="store_true",
                    help="print the plan (what would run, what is skipped and "
                         "why) without running anything")
    ps.set_defaults(func=cmd_suite, skip_existing=False)

    pc = sub.add_parser("coverage",
                        help="print the workload x setup coverage matrix")
    pc.add_argument("--setups", default="all",
                    help="comma-separated setup ids, or 'all-ready' / 'all' [default all]")
    pc.set_defaults(func=cmd_coverage)

    sub.add_parser("report", help="summarize benchmark/results/bench/ as a matrix").set_defaults(func=cmd_report)
    sub.add_parser("table", help="write the comparison tables (md+CSV) from benchmark/results/bench/").set_defaults(func=cmd_table)

    args = p.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
