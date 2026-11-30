#!/usr/bin/env bash
# Write an image to the Blade 3's eMMC over USB with rkdeveloptool.
#
# Usage: scripts/flash-emmc-blade3.sh [image]
#        (default image: blade3/br-output/images/sdcard.img)
#
# The board must be in MaskROM mode: DIP position 4 = ON, USB-C cable from
# its USB0/ADB port (nearest HDMI) to this host, power on USB1/PD.
#
# This overwrites the eMMC, including the vendor image. MaskROM runs from
# on-chip ROM and stays available for recovery. The USB loader in
# blade3/reference/ is not tracked; the README describes how to create it.
set -euo pipefail

OPTEE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMG="${1:-$OPTEE_ROOT/blade3/br-output/images/sdcard.img}"
LOADER="$OPTEE_ROOT/blade3/reference/rk3588_spl_loader_v1.18.113.bin"

[ -f "$IMG" ]    || { echo "no image: $IMG" >&2; exit 1; }
[ -f "$LOADER" ] || { echo "no loader: $LOADER" >&2; exit 1; }
command -v rkdeveloptool >/dev/null || {
	echo "rkdeveloptool is not installed. Install it with:" >&2
	echo "  sudo apt install rkdeveloptool" >&2; exit 1; }

if ! lsusb -d 2207: >/dev/null 2>&1; then
	echo "No Rockchip device on USB (expected 2207:350b)." >&2
	echo "Put the board in MaskROM: DIP 4 = ON, USB-C from USB0/ADB to this host," >&2
	echo "power on USB1/PD, then power-cycle." >&2
	exit 1
fi

echo "Rockchip device present:"; lsusb -d 2207:
echo
echo "About to OVERWRITE the Blade 3 eMMC with:"
echo "  $IMG ($(numfmt --to=iec --suffix=B "$(stat -c %s "$IMG")"))"
echo "The vendor eMMC image will be destroyed. MaskROM stays available for recovery."
read -rp "Type YES to continue: " C
[ "$C" = YES ] || { echo "aborted, nothing written."; exit 1; }

echo "==> loading the USB loader into RAM"
sudo rkdeveloptool db "$LOADER"
sleep 2

echo "==> writing the image to eMMC from sector 0"
sudo rkdeveloptool wl 0 "$IMG"

echo "==> resetting the board"
sudo rkdeveloptool rd || true

echo
echo "Done. Now set DIP position 1 = ON (boot from eMMC), 2/3/4 OFF, and"
echo "power-cycle. Then watch for it with:"
echo "  ./scripts/net-find-board.sh"
