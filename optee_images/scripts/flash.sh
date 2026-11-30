#!/usr/bin/env bash
# Write a board image to a microSD card and read it back.
#
# Usage: scripts/flash.sh {imx8mm|blade3|<image file>} /dev/sdX
#        scripts/flash.sh --list
#
# Only writes to a removable or hotplug whole disk, and asks for confirmation
# after showing the target.
set -euo pipefail

OPTEE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

list_disks() {
	echo "Block devices (RM=1 or HOTPLUG=1 is a removable device):"
	lsblk -o NAME,SIZE,TYPE,RM,HOTPLUG,MODEL,TRAN,MOUNTPOINTS
	echo
	echo "Insert the card, re-run, and look for the device that appeared."
}

[ "${1:-}" = "--list" ] && { list_disks; exit 0; }

BOARD="${1:?usage: flash.sh imx8mm|blade3 /dev/sdX   -- or --list}"
DEV="${2:?usage: flash.sh imx8mm|blade3 /dev/sdX}"

# A path instead of a board name writes that image file.
if [ -f "$BOARD" ]; then
	IMG="$BOARD"; DIR=""; LABEL="custom image $(basename "$BOARD")"
else
	case "$BOARD" in
		imx8mm|imx8mm-evkb|8MMINIILPD4-EVKB) DIR=8MMINIILPD4-EVKB; LABEL="i.MX 8M Mini EVKB" ;;
		blade3|mixtile-blade3)               DIR=blade3;           LABEL="Mixtile Blade 3" ;;
		*) echo "unknown board or missing file: $BOARD" >&2
		   echo "expected imx8mm, blade3, or a path to an image file" >&2; exit 1 ;;
	esac
	IMG="$OPTEE_ROOT/$DIR/br-output/images/sdcard.img"
	[ -f "$IMG" ] || { echo "no image at $IMG -- run scripts/build.sh $BOARD first" >&2; exit 1; }
fi

# Checks on the target device.
[ -b "$DEV" ] || { echo "$DEV is not a block device" >&2; exit 1; }

# lsblk -r (raw) is required: without it the values are padded to column
# width and the string comparisons below never match.
TYPE=$(lsblk -ndro TYPE "$DEV")
RM=$(lsblk -ndro RM "$DEV")
HOTPLUG=$(lsblk -ndro HOTPLUG "$DEV")

if [ "$TYPE" != disk ]; then
	echo "REFUSING: $DEV is a '$TYPE', not a whole disk." >&2
	echo "Write the image to the whole card (e.g. /dev/sdb), not a partition (/dev/sdb1)." >&2
	exit 1
fi

if [ "$RM" != 1 ] && [ "$HOTPLUG" != 1 ]; then
	echo "REFUSING: $DEV is not removable or hotplug -- this looks like an internal disk." >&2
	lsblk -o NAME,SIZE,TYPE,RM,HOTPLUG,MODEL,MOUNTPOINTS "$DEV" >&2
	echo "If you are certain, use dd directly; this script will not do it for you." >&2
	exit 1
fi

# Refuse a device that holds a mounted filesystem of the running system.
while read -r mp; do
	case "$mp" in
		/|/boot|/boot/efi|/home|/recovery) echo "REFUSING: $DEV has $mp mounted from it." >&2; exit 1 ;;
	esac
done < <(lsblk -nro MOUNTPOINTS "$DEV" | grep -v '^$' || true)

echo "About to COMPLETELY ERASE this device:"
lsblk -o NAME,SIZE,TYPE,RM,HOTPLUG,MODEL,TRAN,MOUNTPOINTS "$DEV"
echo
echo "and write: $IMG"
echo "           ($(numfmt --to=iec --suffix=B "$(stat -c %s "$IMG")"), for $LABEL)"
echo
read -rp "Type the device path again to confirm: " CONFIRM
[ "$CONFIRM" = "$DEV" ] || { echo "mismatch -- aborted, nothing written."; exit 1; }

# Unmount partitions the desktop auto-mounted from this card.
for part in $(lsblk -nlro NAME "$DEV" | tail -n +2); do
	if findmnt -rno TARGET "/dev/$part" >/dev/null 2>&1; then
		echo "unmounting /dev/$part"
		sudo umount "/dev/$part"
	fi
done

echo "writing..."
sudo dd if="$IMG" of="$DEV" bs=4M conv=fsync status=progress
sync
echo "verifying (reading back and comparing)..."
if sudo cmp -n "$(stat -c %s "$IMG")" "$DEV" "$IMG"; then
	echo "OK: card matches the image byte for byte."
else
	echo "MISMATCH: the card does not match the image. Do not boot from it." >&2
	exit 1
fi

sudo blockdev --rereadpt "$DEV" 2>/dev/null || true
echo
echo "Done. Before booting $LABEL:"
case "${DIR:-blade3}" in
	blade3) echo "  * NOTE: this board did not boot from microSD in our tests;"
	        echo "    use scripts/flash-emmc-blade3.sh instead."
	        echo "  * power: USB-PD charger on USB1/PD, not the USB0/ADB data port"
	        echo "  * console: UART2 header pins, 115200 baud" ;;
	*)      echo "  * boot switches for microSD (uSDHC2), 1=ON 0=OFF:"
	        echo "        SW1101 = 0110110010"
	        echo "        SW1102 = 0001101000"
	        echo "    The silkscreen is wrong on some boards; follow the hardware user's guide."
	        echo "  * power: 45W USB-C PD supply into J302"
	        echo "  * console: J302 is power -- the console is the micro-B J901,"
	        echo "    higher-numbered of the two ttys it creates (ttyUSB1), 115200 baud" ;;
esac
echo "  * then: ssh root@<board-ip>   (password: optee)"
