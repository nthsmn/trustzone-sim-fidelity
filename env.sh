#!/usr/bin/env bash
# Project environment: paths, pinned source revisions and build settings shared
# by the Makefile, the scripts under sim_env/scripts/ and the dev container.
#
# Usage:  source ./env.sh      (bash or zsh)

# --- Layout -------------------------------------------------------------------
ASILOMAR_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
export ASILOMAR_ROOT

export ASILOMAR_SIM_ENV="${ASILOMAR_ROOT}/sim_env"
export ASILOMAR_SRC="${ASILOMAR_SIM_ENV}/src"              # third-party sources (not tracked)
export ASILOMAR_BUILD="${ASILOMAR_SIM_ENV}/build"          # build outputs (not tracked)
export ASILOMAR_CONFIGS="${ASILOMAR_SIM_ENV}/configs"
export ASILOMAR_SCRIPTS="${ASILOMAR_SIM_ENV}/scripts"
export ASILOMAR_BENCHMARK="${ASILOMAR_ROOT}/benchmark"
export ASILOMAR_RESULTS="${ASILOMAR_BENCHMARK}/results"
export ASILOMAR_WORKLOADS="${ASILOMAR_ROOT}/workloads"
export ASILOMAR_OPTEE_IMAGES="${ASILOMAR_ROOT}/optee_images"

export GEM5_DIR="${ASILOMAR_SRC}/gem5"
export QEMU_DIR="${ASILOMAR_SRC}/qemu"
export OPTEE_DIR="${ASILOMAR_SRC}/optee"                   # OP-TEE qemu_v8 tree (repo tool)
export QEMU_INSTALL_DIR="${ASILOMAR_BUILD}/qemu/install"

# --- Source revisions (the ones the published results were produced with) ------
export GEM5_REPO="https://github.com/gem5/gem5.git"
export GEM5_REF="${GEM5_REF:-v25.1.0.1}"

export QEMU_REPO="https://gitlab.com/qemu-project/qemu.git"
export QEMU_REF="${QEMU_REF:-v10.1.0}"

# OP-TEE qemu_v8 stack: TF-A, OP-TEE OS, Linux and buildroot. The manifest
# snapshot pins every project to a commit; set OPTEE_PINNED_MANIFEST to an empty
# string to follow OPTEE_MANIFEST_REF instead.
export OPTEE_MANIFEST_URL="https://github.com/OP-TEE/manifest.git"
export OPTEE_MANIFEST="${OPTEE_MANIFEST:-qemu_v8.xml}"
export OPTEE_MANIFEST_REF="${OPTEE_MANIFEST_REF:-master}"
export OPTEE_PINNED_MANIFEST="${OPTEE_PINNED_MANIFEST-${ASILOMAR_CONFIGS}/optee-manifest.xml}"

# --- Toolchains ---------------------------------------------------------------
export CROSS_COMPILE_AARCH64="aarch64-linux-gnu-"
export CROSS_COMPILE_AARCH32="arm-linux-gnueabihf-"
export CROSS_COMPILE_BAREMETAL="arm-none-eabi-"

# --- Build settings -----------------------------------------------------------
NPROC="$(nproc 2>/dev/null || echo 4)"
export NPROC
export CCACHE_DIR="${CCACHE_DIR:-${HOME}/.cache/asilomar-ccache}"
export CCACHE_MAXSIZE="${CCACHE_MAXSIZE:-20G}"

export GEM5_ARCH="${GEM5_ARCH:-ARM}"
export GEM5_VARIANT="${GEM5_VARIANT:-opt}"            # debug | opt | fast
export QEMU_TARGETS="${QEMU_TARGETS:-aarch64-softmmu,arm-softmmu}"

# --- Docker -------------------------------------------------------------------
# Host UID/GID are forwarded so files written to the bind mount stay yours.
HOST_UID="$(id -u)"
HOST_GID="$(id -g)"
export HOST_UID HOST_GID
export COMPOSE_PROJECT_NAME="asilomar"

# --- PATH ---------------------------------------------------------------------
case ":${PATH}:" in
  *":${ASILOMAR_SCRIPTS}:"*) ;;
  *) export PATH="${ASILOMAR_SCRIPTS}:${QEMU_INSTALL_DIR}/bin:${PATH}" ;;
esac

asilomar-info() {
  cat <<INFO
ASILOMAR_ROOT   = ${ASILOMAR_ROOT}
GEM5            = ${GEM5_DIR} @ ${GEM5_REF}
QEMU            = ${QEMU_DIR} @ ${QEMU_REF}
OP-TEE          = ${OPTEE_DIR} @ ${OPTEE_PINNED_MANIFEST:-${OPTEE_MANIFEST_REF} (${OPTEE_MANIFEST})}
NPROC           = ${NPROC}
CCACHE_DIR      = ${CCACHE_DIR}
INFO
}
