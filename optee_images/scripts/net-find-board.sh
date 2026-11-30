#!/usr/bin/env bash
# Find a board connected to the host by a direct Ethernet cable.
#
# Usage: scripts/net-find-board.sh <interface>     (the host's wired port, e.g. eth0)
#
# Puts the host's wired port in NetworkManager "shared" mode, which assigns
# the host the default shared-mode address and runs a DHCP server on the
# port. The images run a DHCP client, so the board gets a lease a few seconds
# after reaching userspace and its address is printed.
#
# tcpdump runs alongside. DHCP DISCOVER frames from the board's MAC show that
# the kernel booted and brought the NIC up, even if no lease is obtained.
set -uo pipefail

IFACE="${1:?usage: net-find-board.sh <interface>}"
CON="board-direct"

ip link show "$IFACE" >/dev/null 2>&1 || { echo "no such interface: $IFACE" >&2; exit 1; }

echo "==> configuring $IFACE as a DHCP server (10.42.0.1)"
if ! nmcli -t -f NAME connection show 2>/dev/null | grep -qx "$CON"; then
	nmcli connection add type ethernet ifname "$IFACE" con-name "$CON" \
		ipv4.method shared ipv6.method ignore || {
		echo "could not create the connection (needs authorisation)" >&2; exit 1; }
fi
nmcli connection up "$CON" || { echo "could not bring up $CON" >&2; exit 1; }

echo "==> host address:"
ip -br addr show "$IFACE"
echo
echo "Now power-cycle the board with the cable plugged in."
echo "Watching for it (Ctrl-C to stop)..."
echo

# Watch DHCP traffic and the ARP table together.
sudo timeout 180 tcpdump -lni "$IFACE" -e 'port 67 or port 68 or arp' 2>/dev/null &
TCPDUMP=$!

seen=""
for _ in $(seq 1 180); do
	while read -r ip _ _ mac rest; do
		case "$ip" in
			10.42.0.1|"") continue ;;
		esac
		[ -z "$mac" ] && continue
		if [[ "$seen" != *"$ip"* ]]; then
			seen="$seen $ip"
			echo
			echo "=== FOUND: $ip  (MAC $mac) ==="
			echo "    ssh root@$ip        # password: optee"
		fi
	done < <(ip neigh show dev "$IFACE" 2>/dev/null)
	sleep 1
done

kill "$TCPDUMP" 2>/dev/null
[ -n "$seen" ] || {
	echo
	echo "Nothing appeared."
	echo "If tcpdump showed DHCP/ARP from an unknown MAC, the board IS booting"
	echo "and only the address handoff failed. If it showed nothing at all, the"
	echo "board is not reaching Linux -- try the board's other Ethernet port"
	echo "(only eth0 runs a DHCP client in this image)."
}
