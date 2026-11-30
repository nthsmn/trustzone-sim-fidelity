# Toward Silicon-Accurate Simulation of Arm TrustZone Side Channels

Testbench, workloads, simulator configurations and measurement data for the paper presented at the
60th Asilomar Conference on Signals, Systems, and Computers (2026).

The study asks how faithfully gem5 and QEMU reproduce TrustZone side channels. The same OP-TEE
workloads run unchanged on QEMU, on gem5 in eight cache configurations, and on four silicon cores
(Cortex-A53 on a Raspberry Pi 3 and an i.MX 8M Mini, Cortex-A55 and Cortex-A76 on an RK3588). Each
workload carries an in-run gate that tells whether its mechanism was actually exercised, and every
simulator result is scored against the spread of the four cores rather than against one board.

## Contents

| Folder | |
| --- | --- |
| [`workloads/`](workloads/) | The workloads: Prime+Count, Flush+Reload, Evict+Reload, shared line, set placement, secure-world timing, Spectre v1, a cache-hierarchy check, and two benign OP-TEE test suites. Receiver sources, trusted applications and the guest-side scripts. |
| [`benchmark/`](benchmark/) | `bench.py`, the harness that runs a workload on a setup and parses its output; `setups.toml`, the simulator configurations and boards; `results/`, the published data; `tools/`, the sweep drivers. |
| [`sim_env/`](sim_env/) | Dev container, fetch and build scripts for gem5, QEMU and the OP-TEE stack, the gem5 configuration with all cache profiles, the gem5 patch. |
| [`optee_images/`](optee_images/) | Buildroot recipe and flashing tools for OP-TEE images on the i.MX 8M Mini EVKB and the Mixtile Blade 3. |
| [`analysis/`](analysis/) | Scripts that turn the data into the paper's tables and figures, and their output. |
| [`docs/`](docs/) | [Reproducing the results](docs/reproducing.md), [platforms and setups](docs/platforms.md), [the data](docs/data.md). |

## Paper items

| Item | Source | Regenerate |
| --- | --- | --- |
| Fig. 3, Prime+Count against the working set | `benchmark/results/sweep-*`, `silicon-sweeps/` | `python3 analysis/figures.py fig3` |
| Fig. 4, position against the silicon band | `benchmark/results/bench/` | `python3 analysis/figures.py fig4` |
| Fig. 5, Flush+Reload accuracy and flush gate | `benchmark/results/bench/flush-reload/` | `python3 analysis/figures.py fig5` |
| Table IV, results per platform | `benchmark/results/` | `python3 analysis/tables.py table4` |
| Table V, findings per simulator | `benchmark/results/` | `python3 analysis/tables.py table5` |

The remaining tables and figures of the paper are descriptive (related work, platforms, workloads,
method) and carry no measured data.

## Quick start

Tables and figures from the published data, with Python 3.11+, matplotlib and numpy:

```sh
pip install -r analysis/requirements.txt
make tables figures        # writes analysis/out/
```

One workload on QEMU, from a clean checkout (Docker required):

```sh
source ./env.sh
make docker-build
make fetch-qemu fetch-optee
make qemu optee covert-build
make bench-run SETUP=qemu-func WORKLOAD=flush-reload
```

The gem5 rows additionally need gem5, its firmware and the checkpoints, and the silicon rows need the
boards; both are covered step by step in [docs/reproducing.md](docs/reproducing.md). `make help` lists
every target.

## Reading a result

A run prints `key=value` lines that the harness collects into `run.json` and `aggregate.json`. Two
habits from the paper apply to anything measured with this testbench:

- Read the gate before the accuracy. A row whose gate fails (`flush_works=0`, `evict_works=0`, a refill
  counter at exactly 0) says nothing about the channel, whatever its accuracy.
- On gem5, check the cache configuration first. With gem5's default L1D writeback in front of an
  exclusive L2, read-only data never occupies the L2, and an occupancy channel reads as a clean null.
  [docs/platforms.md](docs/platforms.md) lists what a valid configuration needs.

## Citation

```bibtex
@inproceedings{simon2026trustzonesim,
  author    = {Simon, Nathana{\"e}l and Bois-{}-Baumann, Ga{\'e}tan and Mushtaq, Maria and Apvrille, Ludovic},
  title     = {Toward Silicon-Accurate Simulation of {Arm} {TrustZone} Side Channels},
  booktitle = {60th Asilomar Conference on Signals, Systems, and Computers},
  address   = {Pacific Grove, CA, USA},
  year      = {2026}
}
```

## License and acknowledgements

The code and data are released under the BSD 3-Clause license (see [LICENSE](LICENSE)). The gem5 patch
under `sim_env/configs/gem5/patches/` modifies gem5 and follows gem5's own BSD 3-Clause license. The
Prime+Count receiver and sender are reimplementations after Cho et al., *Prime+Count: Novel Cross-world
Covert Channels on ARM TrustZone* (ACSAC 2018).

This work was supported by the French National Research Agency in the frame of PEPR-ARSENE
(ANR-22-PECY-0004).
