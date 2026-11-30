# Convenience wrapper; run from the repository root. Everything heavy runs in
# the dev container, which bind-mounts the repository at /work. Board setups
# and the analysis scripts run on the host.

HOST_UID := $(shell id -u)
HOST_GID := $(shell id -g)
export HOST_UID HOST_GID

COMPOSE := docker compose
# Non-interactive targets: no TTY, and the container dies with its caller.
RUN     := sim_env/scripts/dev-run.sh
# Interactive targets publish the declared ports (gdb, consoles).
RUN_P   := $(COMPOSE) run --rm --service-ports dev

.DEFAULT_GOAL := help

.PHONY: help docker-build shell \
        fetch fetch-gem5 fetch-qemu fetch-optee \
        gem5 qemu optee run-optee check-optee check-hello check-gem5 \
        covert-build gem5-checkpoint-fw gem5-checkpoint gem5-checkpoints \
        bench-list bench-run bench-all bench-report bench-suite bench-table \
        bench-coverage bench-plan bench-board \
        tables figures clean-build

help: ## Show this help
	@grep -E '^[a-zA-Z0-9_-]+:.*?## ' $(MAKEFILE_LIST) | \
	    awk 'BEGIN {FS = ":.*?## "}; {printf "  \033[36m%-20s\033[0m %s\n", $$1, $$2}'

# ---- Environment and sources -------------------------------------------------
docker-build: ## Build the dev container image
	$(COMPOSE) build dev

shell: ## Interactive shell in the dev container
	$(RUN_P) bash

fetch: ## Fetch gem5, QEMU and the OP-TEE tree at the pinned revisions
	$(RUN) ./sim_env/scripts/fetch-sources.sh all

fetch-gem5: ## Fetch gem5
	$(RUN) ./sim_env/scripts/fetch-sources.sh gem5

fetch-qemu: ## Fetch QEMU
	$(RUN) ./sim_env/scripts/fetch-sources.sh qemu

fetch-optee: ## Fetch/sync the OP-TEE qemu_v8 tree
	$(RUN) ./sim_env/scripts/fetch-sources.sh optee

# ---- Builds ------------------------------------------------------------------
gem5: ## Build gem5 (ARM, opt) with the PMU patch
	$(RUN) ./sim_env/scripts/build-gem5.sh

qemu: ## Build QEMU (aarch64-softmmu)
	$(RUN) ./sim_env/scripts/build-qemu.sh

optee: ## Build the OP-TEE qemu_v8 stack (TF-A, OP-TEE, Linux, rootfs)
	$(RUN) ./sim_env/scripts/build-optee.sh

covert-build: ## Build the workload binaries and trusted applications
	$(RUN) ./workloads/covert-channel/build.sh

run-optee: ## Boot the OP-TEE stack in QEMU (interactive, inside tmux)
	$(RUN_P) tmux new-session -s optee ./sim_env/scripts/run-optee.sh

check-optee: ## QEMU: headless boot + full xtest
	$(RUN) ./sim_env/scripts/check-optee.sh

check-hello: ## QEMU: headless boot + hello-world TA
	$(RUN) ./sim_env/scripts/check-hello.sh

check-gem5: ## gem5: cold boot of TF-A + OP-TEE, hello-world TA + xtest (~15 min)
	$(RUN) ./sim_env/scripts/check-gem5.sh

# ---- gem5 checkpoints --------------------------------------------------------
# A checkpoint is tied to the cache profile, the guest PMU setting and the
# rootfs it was taken with; each setup in benchmark/setups.toml names the one it
# restores. GEM5_ALLOW_BROKEN_CACHE=1 lets the Stock profile keep gem5's default
# L1D writeback, which the configuration guard otherwise rejects.
CPT := ./sim_env/scripts/make-gem5-checkpoint.sh

gem5-checkpoint-fw: ## Build the checkpoint firmware and both rootfs images
	$(RUN) ./sim_env/scripts/build-gem5-checkpoint-fw.sh
	$(RUN) env GEM5_CPT_TAG=pmu2 ./sim_env/scripts/build-gem5-checkpoint-fw.sh

gem5-checkpoint: ## Take one checkpoint: make gem5-checkpoint CPT_ENV='GEM5_CACHE_PROFILE=a53'
	$(RUN) env $(CPT_ENV) $(CPT)

gem5-checkpoints: ## Take the five checkpoints the setups restore (~16 min each)
	$(RUN) env GEM5_ALLOW_BROKEN_CACHE=1 $(CPT)
	$(RUN) env GEM5_CACHE_PROFILE=a53 GEM5_WITH_PMU=1 $(CPT)
	$(RUN) env GEM5_ALLOW_BROKEN_CACHE=1 GEM5_CPT_TAG=pmu2 GEM5_WITH_PMU=1 $(CPT)
	$(RUN) env GEM5_CACHE_PROFILE=a53 GEM5_CPT_TAG=pmu2 GEM5_WITH_PMU=1 $(CPT)
	$(RUN) env GEM5_CACHE_PROFILE=a76-l3 GEM5_CPT_TAG=pmu2 GEM5_WITH_PMU=1 $(CPT)

# ---- Benchmark (benchmark/bench.py) ------------------------------------------
WORKLOAD  ?= hello-tee
SETUP     ?= qemu-func
WORKLOADS ?= all
SETUPS    ?= all-ready
REPEAT    ?= 3

bench-list: ## List the registered setups
	$(RUN) python3 benchmark/bench.py list

bench-run: ## Run one cell: make bench-run SETUP=gem5-timing-cpt-a53 WORKLOAD=covert-channel [BENCH_EXTRA='--guest-env K=V']
	$(RUN) python3 benchmark/bench.py run --setup $(SETUP) --workload $(WORKLOAD) $(BENCH_EXTRA)

bench-all: ## Run WORKLOAD on every ready simulator setup
	$(RUN) python3 benchmark/bench.py run --all --workload $(WORKLOAD)

bench-suite: ## Run WORKLOADS x SETUPS, REPEAT times each
	$(RUN) python3 benchmark/bench.py suite --workloads $(WORKLOADS) --setups $(SETUPS) --repeat $(REPEAT)

bench-plan: ## Dry run of the full matrix: what would run, what is skipped and why
	$(RUN) python3 benchmark/bench.py suite --workloads all --setups all-ready --skip-existing --dry-run

bench-coverage: ## Workload x setup matrix: which cells have results
	python3 benchmark/bench.py coverage

bench-report: ## Summarise benchmark/results/bench/ as a matrix
	python3 benchmark/bench.py report

bench-table: ## Write the harness's per-workload comparison tables (md + csv)
	python3 benchmark/bench.py table

# Boards are reached over SSH from the host (see benchmark/boards.env.example),
# so this target does not use the container. Needs python3 >= 3.11.
bench-board: ## Run one cell on a board: make bench-board SETUP=imx8mm-a53 WORKLOAD=covert-channel [REPEAT=5]
	python3 benchmark/bench.py run --setup $(SETUP) --workload $(WORKLOAD) --repeat $(REPEAT)

# ---- Paper tables and figures (host; needs matplotlib and numpy) ---------------
tables: ## Regenerate Tables IV and V into analysis/out/
	python3 analysis/tables.py

figures: ## Regenerate Figs. 3, 4 and 5 into analysis/out/
	python3 analysis/figures.py

clean-build: ## Remove sim_env/build/ (keeps the sources)
	rm -rf sim_env/build/* && touch sim_env/build/.gitkeep
