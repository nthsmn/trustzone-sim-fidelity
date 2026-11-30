# Build environment for the OP-TEE images (i.MX 8M Mini EVKB, Mixtile Blade 3).
# Ubuntu 22.04 with the host packages needed by buildroot, OP-TEE, TF-A and
# U-Boot.
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
ENV LANG=C.UTF-8

RUN apt-get update && apt-get install -y --no-install-recommends \
      adb acpica-tools autoconf automake bc bison build-essential ca-certificates \
      ccache cpio cscope curl device-tree-compiler expect fastboot flex ftp-upload \
      gdisk git gnupg gperf iasl libattr1-dev libcap-dev libcap-ng-dev libfdt-dev \
      libftdi-dev libglib2.0-dev libgmp-dev libhidapi-dev libmpc-dev libncurses5-dev \
      libpixman-1-dev libslirp-dev libssl-dev libtool libusb-1.0-0-dev make mtools \
      netcat-openbsd ninja-build python3 python3-cryptography python3-pip \
      python3-pyelftools python3-serial python-is-python3 rsync swig unzip uuid-dev \
      wget xdg-utils xterm xz-utils zlib1g-dev zip file sudo locales less vim-tiny \
      gcc-aarch64-linux-gnu g++-aarch64-linux-gnu gcc-arm-linux-gnueabihf \
      libgnutls28-dev libguestfs-tools parted dosfstools e2fsprogs kmod \
      pkg-config texinfo help2man lz4 lzop \
    && rm -rf /var/lib/apt/lists/*

# `repo`, for fetching OP-TEE and NXP manifests.
RUN curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo -o /usr/local/bin/repo \
    && chmod a+x /usr/local/bin/repo

RUN pip3 install --no-cache-dir pycryptodome pyelftools

# Run as the invoking user so that files on the bind mount keep its ownership.
ARG UID=1000
ARG GID=1000
RUN groupadd -g $GID builder 2>/dev/null || true \
    && useradd -m -u $UID -g $GID -s /bin/bash builder 2>/dev/null || true \
    && echo "builder ALL=(ALL) NOPASSWD:ALL" > /etc/sudoers.d/builder

USER builder
WORKDIR /work
RUN git config --global user.name "OP-TEE Builder" \
    && git config --global user.email "builder@localhost" \
    && git config --global color.ui false
