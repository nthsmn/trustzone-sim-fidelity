#!/usr/bin/env bash
# Open a board's debug serial console at the baud rate its image uses.
#
# Usage: scripts/console.sh {imx8mm|blade3} [/dev/ttyUSB0]
set -euo pipefail

BOARD="${1:?usage: console.sh imx8mm|blade3 [device]}"

case "$BOARD" in
	imx8mm|imx8mm-evkb|8MMINIILPD4-EVKB)
		BAUD=115200; LABEL="i.MX 8M Mini EVKB"
		# The debug port J901 creates two ttys. On the tested board the
		# Cortex-A53 console is the higher-numbered one (FTDI channel B),
		# contrary to NXP's getting-started guide.
		HINT="J901 debug port, higher-numbered tty of the two (usually ttyUSB1); the other is the Cortex-M4" ;;
	blade3|mixtile-blade3)
		# This image uses 115200 at every boot stage, not the RK3588
		# default of 1500000.
		BAUD=115200; LABEL="Mixtile Blade 3"
		HINT="UART2 header pins UART2_TX_M0_DEBUG / UART2_RX_M0_DEBUG, 3.3V" ;;
	*) echo "unknown board: $BOARD (expected imx8mm or blade3)" >&2; exit 1 ;;
esac

DEV="${2:-}"
if [ -z "$DEV" ]; then
	mapfile -t found < <(ls /dev/ttyUSB* /dev/ttyACM* 2>/dev/null || true)
	case "${#found[@]}" in
		0) echo "No USB serial adapter found (/dev/ttyUSB*, /dev/ttyACM*)." >&2
		   echo "Plug the adapter in, then: dmesg | tail   to see which device it became." >&2
		   exit 1 ;;
		1) DEV="${found[0]}" ;;
		*) echo "Several serial devices found; pass one explicitly:" >&2
		   printf '  %s\n' "${found[@]}" >&2; exit 1 ;;
	esac
fi

[ -c "$DEV" ] || { echo "$DEV is not a character device" >&2; exit 1; }
if [ ! -r "$DEV" ] || [ ! -w "$DEV" ]; then
	echo "No access to $DEV. Either run with sudo, or add yourself to the group that owns it:" >&2
	echo "  sudo usermod -aG $(stat -c %G "$DEV") \$USER   # then log out and back in" >&2
	exit 1
fi

echo "$LABEL on $DEV at $BAUD baud (8N1, no flow control)"
echo "  $HINT"

if command -v tio >/dev/null; then
	echo "  quit: Ctrl-T then Q"; exec tio -b "$BAUD" "$DEV"
elif command -v picocom >/dev/null; then
	echo "  quit: Ctrl-A then Ctrl-X"; exec picocom -b "$BAUD" --flow n "$DEV"
elif command -v minicom >/dev/null; then
	echo "  quit: Ctrl-A then X"; exec minicom -D "$DEV" -b "$BAUD" -8
elif command -v screen >/dev/null; then
	echo "  quit: Ctrl-A then K"
	echo "  note: screen can be unreliable at $BAUD; prefer tio or picocom." >&2
	exec screen "$DEV" "$BAUD"
else
	echo >&2
	echo "No serial terminal installed. Install one:" >&2
	echo "  sudo apt install tio        # best at high baud rates" >&2
	echo "  sudo apt install picocom" >&2
	exit 1
fi
