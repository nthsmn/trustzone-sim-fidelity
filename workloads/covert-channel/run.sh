#!/bin/sh
# Prime+Count: run the receiver in the guest.
#
# /usr/bin/covert_recv primes an L2-sized working set, invokes the sender TA
# (9b31f7aa-...) through /dev/tee0 and counts L2 refills to recover each bit.
# The receiver and the TA must already be in the rootfs
# (sim_env/scripts/covert-rootfs.sh); the harness delivers only this script.
#
# Env, set per setup:
#   COVERT_KIB      primed working set in KiB   (default: L2 size - 64)
#   COVERT_BITS     bits to transmit            (default 200, 100 on gem5)
#   COVERT_LEVEL    1=L1D(0x03) 2=L2(0x17)      (default 2)
#   COVERT_CONTROL  0=normal 1=pinned-bit0 2=no-invoke 3=pinned-bit1 (default 0)
#   COVERT_SEED     message seed                (default 12345)
#   COVERT_CPU      CPU the receiver pins to    (default 2)
NAME=covert-channel
echo "ASILOMAR-BEGIN $NAME"
# tee-supplicant serves TA loads from /lib/optee_armtz; start it if idle.
if [ -x /usr/sbin/tee-supplicant ] && ! pidof tee-supplicant >/dev/null 2>&1; then
	/usr/sbin/tee-supplicant -d /dev/teepriv0 2>&1 || true
	sleep 1
fi

# Size the working set to this machine's L2: capacity eviction needs the
# working set plus the TA's 64 KiB footprint to exceed L2, so prime L2 - 64 KiB
# (448 for a 512 KiB L2). COVERT_KIB overrides the detection.
detect_l2_kib() {
	for d in /sys/devices/system/cpu/cpu*/cache/index*; do
		[ -r "$d/level" ] || continue
		[ "$(cat "$d/level" 2>/dev/null)" = "2" ] || continue
		sz=$(cat "$d/size" 2>/dev/null)
		case "$sz" in
		*K) echo "${sz%K}"; return;;
		*M) echo $(( ${sz%M} * 1024 )); return;;
		esac
	done
}

KIB=${COVERT_KIB:-}
if [ -z "$KIB" ]; then
	# Show the cacheinfo the guest exposes.
	echo "cacheinfo: $(ls /sys/devices/system/cpu/cpu0/cache/ 2>/dev/null | tr '\n' ' ')"
	for d in /sys/devices/system/cpu/cpu0/cache/index*; do
		[ -d "$d" ] || continue
		echo "  $(basename "$d"): level=$(cat "$d/level" 2>/dev/null) type=$(cat "$d/type" 2>/dev/null) size=$(cat "$d/size" 2>/dev/null)"
	done
	L2KB=$(detect_l2_kib)
	if [ -n "$L2KB" ] && [ "$L2KB" -gt 128 ]; then
		KIB=$(( L2KB - 64 ))
		echo "detected L2=${L2KB} KiB -> working set ${KIB} KiB"
	elif [ -x /usr/bin/m5 ]; then
		# gem5 guest (the checkpoint rootfs ships m5) without cacheinfo:
		# assume the 1 MiB L2 of gem5's stock configuration. Setups with
		# another geometry set COVERT_KIB.
		KIB=960
		echo "gem5 (no cacheinfo) -> working set ${KIB} KiB (assumes 1 MiB L2)"
	else
		KIB=448
		echo "L2 size unknown -> working set ${KIB} KiB (default)"
	fi
fi
# Each bit is a full secure-world round trip, which is slow on a gem5 timing
# model, so fewer bits are sent there (m5 is only present in the gem5 rootfs).
if [ -n "$COVERT_BITS" ]; then
	BITS=$COVERT_BITS
elif [ -x /usr/bin/m5 ]; then
	BITS=100
else
	BITS=200
fi
LEVEL=${COVERT_LEVEL:-2}
CONTROL=${COVERT_CONTROL:-0}

rc=0
# Optional idle period right before the first secure-world entry
# (COVERT_PRE_SLEEP_MS or TEE_PRE_SLEEP_MS in ms, COVERT_PRE_SLEEP in s;
# default 0 = off): a workaround for gem5 O3 runs in which a TEE session opened
# from a busy core does not complete. usleep is preferred because BusyBox sleep
# may not take fractions; the path taken is echoed.
_pre_ms="${COVERT_PRE_SLEEP_MS:-${TEE_PRE_SLEEP_MS:-0}}"
if [ "${COVERT_PRE_SLEEP:-0}" != "0" ]; then
	_pre_ms=$(( ${COVERT_PRE_SLEEP} * 1000 ))
fi
if [ "${_pre_ms}" != "0" ]; then
	if command -v usleep >/dev/null 2>&1; then
		echo "pre-sleep ${_pre_ms}ms via usleep (O3 quiesce)"
		usleep $(( _pre_ms * 1000 ))
	else
		_s=$(( (_pre_ms + 999) / 1000 ))
		echo "pre-sleep ${_pre_ms}ms -> sleep ${_s}s (no usleep) (O3 quiesce)"
		sleep "${_s}"
	fi
fi
if [ -x /usr/bin/covert_recv ]; then
	echo "running: covert_recv $KIB $BITS $LEVEL $CONTROL"
	# A fixed seed makes the transmitted message reproducible. Without one
	# covert_recv seeds from the time and pid, and two runs of the same
	# setup send different messages.
	/usr/bin/covert_recv "$KIB" "$BITS" "$LEVEL" "$CONTROL" "${COVERT_SEED:-12345}" 2>&1 || rc=$?
else
	echo "covert_recv not found in rootfs — inject the overlay (scripts/covert-rootfs.sh)"
	rc=127
fi

echo "ASILOMAR-END $NAME rc=$rc"
