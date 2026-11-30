#!/usr/bin/env bash
# Loopback test for a USB-serial adapter.
#
# Usage: scripts/serial-loopback.sh [/dev/ttyUSB0] [baud]
#
# Disconnect the adapter from the board and join its TX and RX leads (orange
# and yellow on an FTDI C232HM), then run this.
#
#   PASS: adapter, cable, driver and baud rate work, so a silent console is
#         caused on the board side.
#   FAIL: the fault is on the adapter side.
set -uo pipefail

DEV="${1:-/dev/ttyUSB0}"
BAUD="${2:-1500000}"

[ -c "$DEV" ] || { echo "$DEV is not a character device" >&2; exit 1; }
if holder=$(fuser "$DEV" 2>/dev/null) && [ -n "${holder// /}" ]; then
	echo "$DEV is held by:" >&2; fuser -v "$DEV" 2>&1 | tail -n +2 >&2
	echo "Quit that program first (in tio: Ctrl-T then Q)." >&2
	exit 1
fi

# Open the port before configuring it. stty -F opens and closes the device,
# and USB-serial drivers reset termios on last close, which would discard the
# baud rate set below.
exec 3<>"$DEV" || { echo "cannot open $DEV" >&2; exit 1; }

stty -F "$DEV" "$BAUD" cs8 -cstopb -parenb -crtscts -ixon -ixoff \
	-icanon -echo -onlcr -hupcl min 0 time 10 2>/dev/null \
	|| { echo "stty failed: $BAUD may not be supported by this adapter" >&2; exec 3>&-; exit 1; }

echo "port settings now in force:"
stty -F "$DEV" | sed 's/^/  /'

try_baud() {
	local baud="$1"
	stty -F "$DEV" "$baud" cs8 -cstopb -parenb -crtscts -ixon -ixoff \
		-icanon -echo -onlcr -hupcl min 0 time 10 2>/dev/null || {
		echo "  $baud: rejected by driver"; return 1; }

	local msg="loopback-$baud"
	timeout 0.3 cat <&3 >/dev/null 2>&1 || true      # drain anything stale
	printf '%s\n' "$msg" >&3
	local got
	got=$(timeout 2 dd bs=1 count=$(( ${#msg} + 1 )) <&3 2>/dev/null | tr -d '\r\n\0')
	if [ "$got" = "$msg" ]; then
		echo "  $baud: PASS"
		return 0
	fi
	if [ -n "$got" ]; then
		echo "  $baud: got something but garbled: $(printf '%s' "$got" | od -c | head -1)"
	else
		echo "  $baud: nothing"
	fi
	return 1
}

echo "testing loopback (bridge ORANGE to YELLOW, nothing else connected):"
pass=""
for b in "$BAUD" 115200 9600; do
	try_baud "$b" && { pass="$b"; break; }
done
exec 3>&-

echo
if [ -n "$pass" ]; then
	echo "PASS at $pass baud: adapter, cable and driver all work."
	[ "$pass" = "$BAUD" ] || echo "NOTE: failed at $BAUD but worked at $pass -- suspect the high rate."
	echo "A silent console is therefore board-side: TX/RX crossed, GND connected,"
	echo "correct header pins, boot-mode switches set, and the board actually powered."
	exit 0
fi
echo "FAIL at every rate."
echo "If ORANGE and YELLOW really are bridged, the adapter is not doing UART."
echo "The C232HM is sold as an MPSSE (JTAG/SPI) cable; check with:"
echo "  lsusb -v -d 0403:6014 | grep -i -A2 interface"
exit 1
