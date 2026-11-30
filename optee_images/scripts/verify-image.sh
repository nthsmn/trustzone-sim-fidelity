#!/usr/bin/env bash
# Check that a built image contains OP-TEE and the userland needed to use it.
#
# Usage: scripts/verify-image.sh {imx8mm|blade3}
#
# If binman drops the OP-TEE entry from the FIT (wrong image format for the
# node), the build still exits 0 and the image boots, but without a secure
# world: /dev/tee0 is absent and every OP-TEE application fails.
set -uo pipefail

OPTEE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BOARD="${1:?usage: verify-image.sh imx8mm|blade3}"

# Same board names as flash.sh. An unknown name is rejected here, so that
# it is not reported as a failed image.
case "$BOARD" in
	imx8mm|imx8mm-evkb|8MMINIILPD4-EVKB) DIR=8MMINIILPD4-EVKB ;;
	blade3|mixtile-blade3)               DIR=blade3 ;;
	*) echo "unknown board: $BOARD -- expected imx8mm or blade3" >&2; exit 1 ;;
esac

OUT="$OPTEE_ROOT/$DIR/br-output"
[ -d "$OUT" ] || { echo "no build output at $OUT -- run scripts/build.sh $BOARD first" >&2; exit 1; }
IMAGES="$OUT/images"

fail=0
ok()   { printf '  \033[32mPASS\033[0m %s\n' "$1"; }
bad()  { printf '  \033[31mFAIL\033[0m %s\n' "$1"; fail=1; }

check_file() {
	if [ -s "$IMAGES/$1" ]; then ok "$1 present ($(stat -c %s "$IMAGES/$1") bytes)"
	else bad "$1 missing or empty"; fi
}

echo "Boot image:"
check_file sdcard.img

# OP-TEE inside the bootloader FIT.
itb=$(find "$OUT/build" -maxdepth 2 -name 'u-boot.itb' 2>/dev/null | head -1)
if [ -n "$itb" ] && [ -x "$OUT/host/bin/mkimage" ]; then
	tee_bytes=$("$OUT/host/bin/mkimage" -l "$itb" 2>/dev/null \
		| awk '/Image [0-9]+ \(tee/{f=1} f&&/Data Size:/{print $3; exit}')
	if [ -n "$tee_bytes" ] && [ "$tee_bytes" -gt 0 ] 2>/dev/null; then
		ok "FIT contains OP-TEE ($tee_bytes bytes)"
	else
		bad "FIT has no OP-TEE payload (size='${tee_bytes:-absent}') -- image would boot with NO secure world"
	fi
else
	bad "could not locate u-boot.itb / mkimage to inspect the FIT"
fi

# Normal-world userland inside the rootfs.
rootfs="$IMAGES/rootfs.ext4"
[ -e "$rootfs" ] || rootfs="$IMAGES/rootfs.ext2"
if [ -e "$rootfs" ]; then
	listing=$(debugfs -R "ls -l /usr/bin" "$rootfs" 2>/dev/null)
	sbin=$(debugfs -R "ls -l /usr/sbin" "$rootfs" 2>/dev/null)
	tas=$(debugfs -R "ls -l /lib/optee_armtz" "$rootfs" 2>/dev/null)
	for t in xtest optee_example_hello_world; do
		grep -q " $t\$\| $t " <<<"$listing" && ok "rootfs has $t" || bad "rootfs missing $t"
	done
	grep -q "tee-supplicant" <<<"$sbin$listing" && ok "rootfs has tee-supplicant" || bad "rootfs missing tee-supplicant"
	grep -q "sshd" <<<"$sbin$listing" && ok "rootfs has sshd" || bad "rootfs missing sshd"
	n_ta=$(grep -co '\.ta' <<<"$tas")
	[ "$n_ta" -gt 0 ] && ok "rootfs has $n_ta trusted applications in /lib/optee_armtz" \
		|| bad "no trusted applications in /lib/optee_armtz"
else
	bad "no rootfs image found"
fi

echo
if [ "$fail" -eq 0 ]; then
	echo "OK: $DIR image contains OP-TEE, its userland and an SSH server."
else
	echo "PROBLEMS FOUND in $DIR -- see FAIL lines above." >&2
fi
exit "$fail"
