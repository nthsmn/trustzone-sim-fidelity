#!/usr/bin/env bash
# Build the OP-TEE image (sdcard.img) for one board.
#
# Usage: scripts/build.sh {imx8mm|blade3} [extra make args...]
#
# The build runs in the optee-build container; the host needs docker and git.
# Build tree and image go to the board's build folder, which is not tracked.
set -euo pipefail

OPTEE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BOARD="${1:?usage: build.sh imx8mm|blade3 [make args...]}"
shift || true

case "$BOARD" in
	imx8mm|imx8mm-evkb|8MMINIILPD4-EVKB)
		DIR=8MMINIILPD4-EVKB
		DEFCONFIG=imx8mm_evkb_optee_defconfig
		;;
	blade3|mixtile-blade3)
		DIR=blade3
		DEFCONFIG=mixtile_blade3_optee_defconfig
		;;
	*)
		echo "unknown board: $BOARD (expected imx8mm or blade3)" >&2
		exit 1
		;;
esac

JOBS="${JOBS:-$(nproc)}"

# Build the container image on first use.
if ! docker image inspect optee-build:22.04 >/dev/null 2>&1; then
	echo "==> building optee-build:22.04"
	docker build \
		--build-arg UID="$(id -u)" --build-arg GID="$(id -g)" \
		-t optee-build:22.04 "$OPTEE_ROOT/docker"
fi

# Each board has its own buildroot checkout.
if [ ! -d "$OPTEE_ROOT/$DIR/buildroot" ]; then
	echo "==> fetching buildroot for $DIR"
	git clone --depth=1 -b 2026.02.2 https://github.com/buildroot/buildroot.git \
		"$OPTEE_ROOT/$DIR/buildroot"
fi

echo "==> configuring $DIR ($DEFCONFIG)"
"$OPTEE_ROOT/scripts/dbuild.sh" "$DIR/buildroot" \
	make BR2_EXTERNAL=/work/br2-external "O=/work/$DIR/br-output" "$DEFCONFIG"

IMAGES="$OPTEE_ROOT/$DIR/br-output/images"

# i.MX8M: U-Boot's binman needs the OP-TEE image without the 28-byte v1
# header. Given the headered tee.bin it marks the entry absent and writes a
# zero-length TEE node without reporting an error. Buildroot installs only
# the headered tee.bin, so build OP-TEE first and copy tee-raw.bin over it.
# Rockchip is unaffected: its FIT takes tee.elf.
if [ "$DIR" = 8MMINIILPD4-EVKB ]; then
	echo "==> building OP-TEE first (to install the raw image for binman)"
	"$OPTEE_ROOT/scripts/dbuild.sh" "$DIR/buildroot" \
		make BR2_EXTERNAL=/work/br2-external "O=/work/$DIR/br-output" optee-os \
		2>&1 | tee "$OPTEE_ROOT/$DIR/build.log"
	cp -f "$IMAGES/tee-raw.bin" "$IMAGES/tee.bin"
	echo "==> installed headerless tee.bin ($(stat -c %s "$IMAGES/tee.bin") bytes)"
	TEE_LOG_APPEND="-a"
fi

echo "==> building $DIR with -j$JOBS (log: $DIR/build.log)"
"$OPTEE_ROOT/scripts/dbuild.sh" "$DIR/buildroot" \
	make BR2_EXTERNAL=/work/br2-external "O=/work/$DIR/br-output" "-j$JOBS" "$@" \
	2>&1 | tee ${TEE_LOG_APPEND:-} "$OPTEE_ROOT/$DIR/build.log"

echo "==> verifying OP-TEE is present in the boot image"
"$OPTEE_ROOT/scripts/verify-image.sh" "$DIR"

echo "==> image: $DIR/br-output/images/sdcard.img"
ls -lh "$IMAGES/"
