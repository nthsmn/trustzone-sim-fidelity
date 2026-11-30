# ==============================================================================
# Development image with the dependencies needed to build and run:
#   - gem5 (Arm, full-system)
#   - QEMU (aarch64-softmmu, TCG)
#   - OP-TEE / TF-A / Linux cross-builds (aarch64 + arm-none-eabi)
#
# Sources and build artifacts live in the bind-mounted workspace (/work), not
# in the image, so the image only changes when dependencies change.
# ==============================================================================
FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive
ENV LANG=C.UTF-8 LC_ALL=C.UTF-8 TZ=Etc/UTC

RUN apt-get update && apt-get install -y --no-install-recommends \
    # --- general build tooling ---
    build-essential git git-lfs ca-certificates curl wget rsync unzip xz-utils \
    cmake ninja-build pkg-config autoconf automake libtool m4 bc bison flex \
    ccache gdb-multiarch python-is-python3 sudo file less vim-tiny \
    # --- python (gem5 scons, QEMU meson, OP-TEE scripts) ---
    python3 python3-dev python3-venv python3-pip \
    python3-pyelftools python3-cryptography python3-serial python3-setuptools \
    # --- gem5 ---
    scons libprotobuf-dev protobuf-compiler libprotoc-dev \
    libgoogle-perftools-dev libboost-all-dev libhdf5-serial-dev \
    libpng-dev libelf-dev libcapstone-dev zlib1g-dev \
    # --- QEMU ---
    libglib2.0-dev libpixman-1-dev libfdt-dev libslirp-dev \
    libcap-ng-dev libattr1-dev libssl-dev libaio-dev liburing-dev \
    # --- firmware / OP-TEE stack ---
    device-tree-compiler uuid-dev libgmp-dev libmpc-dev libncurses-dev \
    # u-boot host tools (mkeficapsule) need gnutls
    libgnutls28-dev \
    libusb-1.0-0-dev libhidapi-dev libftdi-dev swig acpica-tools \
    cpio kmod mtools gdisk e2fsprogs expect netcat-openbsd socat telnet \
    # tmux: OP-TEE's `make run-only` launches its consoles in tmux panes
    tmux \
    # --- cross toolchains ---
    gcc-aarch64-linux-gnu g++-aarch64-linux-gnu \
    gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf \
    gcc-arm-none-eabi libnewlib-arm-none-eabi \
    && rm -rf /var/lib/apt/lists/*

# Google `repo` tool (OP-TEE manifest)
RUN curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo \
        -o /usr/local/bin/repo \
    && chmod a+rx /usr/local/bin/repo

# --- non-root user matching the host UID/GID ----------------------------------
# Ubuntu 24.04 ships a default 'ubuntu' user at UID 1000; remove it so the
# host UID can take its place and bind-mounted files keep host ownership.
ARG USERNAME=dev
ARG UID=1000
ARG GID=1000
RUN userdel -r ubuntu 2>/dev/null || true \
    && groupadd -g "${GID}" "${USERNAME}" 2>/dev/null || true \
    && useradd -m -u "${UID}" -g "${GID}" -s /bin/bash "${USERNAME}" \
    && echo "${USERNAME} ALL=(ALL) NOPASSWD:ALL" > /etc/sudoers.d/90-${USERNAME} \
    && chmod 0440 /etc/sudoers.d/90-${USERNAME} \
    # pre-create the ccache mount point so the named volume inherits ownership
    && install -d -o "${UID}" -g "${GID}" /ccache

USER ${USERNAME}
WORKDIR /work

# ccache in front of the native and cross compilers
ENV PATH="/usr/lib/ccache:${PATH}" \
    CCACHE_DIR=/ccache

# `repo` wants an identity for its internal git operations
RUN git config --global user.name "asilomar dev" \
    && git config --global user.email "dev@asilomar.local" \
    && git config --global color.ui false

CMD ["/bin/bash"]
