#!/bin/sh
# Set placement: the set-resolved, paired, constant-duration receiver. Invokes
# the same TA command at two memref offsets and checks whether per-set L2
# eviction follows the offset. Needs the guest PMU and /proc/self/pagemap.
# Env: COVERT_TRIALS, COVERT_DEPTH, COVERT_BIT, COVERT_OFFA, COVERT_OFFB,
# COVERT_ARENA_MB, COVERT_CPU, COVERT_SOLO, COVERT_L2_SETS, COVERT_L2_WAYS.
NAME=covert-set
echo "ASILOMAR-BEGIN $NAME"
if [ -x /usr/sbin/tee-supplicant ] && ! pidof tee-supplicant >/dev/null 2>&1; then
	/usr/sbin/tee-supplicant -d /dev/teepriv0 2>&1 || true
	sleep 1
fi
TRIALS=${COVERT_TRIALS:-48}
# Prime lines per set. 16 matches a 16-way L2; a higher value adds self-eviction
# noise without raising the signal.
DEPTH=${COVERT_DEPTH:-16}
BIT=${COVERT_BIT:-1}
OFFA=${COVERT_OFFA:-0}
OFFB=${COVERT_OFFB:-2048}
ARENA=${COVERT_ARENA_MB:-24}
# COVERT_SOLO=1 offlines every core except the receiver's (cpu 2) to remove
# contention from the other cores on the shared L2. Best effort: hotplug of
# cpu0 may be refused.
if [ "${COVERT_SOLO:-0}" = "1" ]; then
	keep=2
	for d in /sys/devices/system/cpu/cpu[0-9]*; do
		n=${d##*/cpu}
		[ "$n" = "$keep" ] && continue
		[ -w "$d/online" ] || continue
		if echo 0 > "$d/online" 2>/dev/null; then
			echo "solo: offlined cpu$n"
		else
			echo "solo: cpu$n offline refused"
		fi
	done
	echo "solo: online CPUs now = $(cat /sys/devices/system/cpu/online 2>/dev/null)"
fi
rc=0
# Optional idle period before the first secure-world entry (TEE_PRE_SLEEP_MS,
# default 0 = off): a workaround for gem5 O3 runs in which a TEE session opened
# from a busy core does not complete. usleep is preferred because BusyBox sleep
# may not take fractions; the path taken is echoed.
if [ "${TEE_PRE_SLEEP_MS:-0}" != "0" ]; then
	if command -v usleep >/dev/null 2>&1; then
		echo "pre-sleep ${TEE_PRE_SLEEP_MS}ms via usleep (O3 quiesce)"
		usleep $(( ${TEE_PRE_SLEEP_MS} * 1000 ))
	else
		echo "pre-sleep ${TEE_PRE_SLEEP_MS}ms -> sleep 1s (no usleep) (O3 quiesce)"
		sleep 1
	fi
fi
# COVERT_L2_SETS / COVERT_L2_WAYS give covert_setrecv the L2 geometry when the
# guest kernel cannot. The receiver reads sets and ways from sysfs cacheinfo;
# gem5's device tree has no cache nodes, so there it falls back to 512 sets x
# 16 ways, which is wrong for gem5's Stock L2 (1024 x 16) and the A76-matched
# one (1024 x 8). When both are set, a minimal cacheinfo tree (index2 only) is
# mounted over the receiver cpu's sysfs cache directory for this run; the
# receiver prints the geometry it used ("COVERT l2_sets=..."). Unset, nothing
# changes. If the override cannot be applied the run fails with rc=97.
GEOM_MNT=""
if [ -n "${COVERT_L2_SETS:-}${COVERT_L2_WAYS:-}" ]; then
	GCPU=${COVERT_CPU:-2}
	GDIR=/sys/devices/system/cpu/cpu$GCPU
	if [ -z "${COVERT_L2_SETS:-}" ] || [ -z "${COVERT_L2_WAYS:-}" ]; then
		echo "l2 geometry override FAILED: set both COVERT_L2_SETS and COVERT_L2_WAYS"; rc=97
	else
		if [ -d "$GDIR/cache" ]; then GEOM_MNT="$GDIR/cache"; GIDX="$GDIR/cache/index2"
		else GEOM_MNT="$GDIR"; GIDX="$GDIR/cache/index2"; fi
		if mount -t tmpfs none "$GEOM_MNT" 2>/dev/null || mount -t ramfs none "$GEOM_MNT" 2>/dev/null; then
			mkdir -p "$GIDX"
			echo 2 > "$GIDX/level"
			echo Unified > "$GIDX/type"
			echo "$COVERT_L2_SETS" > "$GIDX/number_of_sets"
			echo "$COVERT_L2_WAYS" > "$GIDX/ways_of_associativity"
			echo "l2 geometry override: $COVERT_L2_SETS sets x $COVERT_L2_WAYS ways (cpu $GCPU, tmpfs on $GEOM_MNT)"
		else
			echo "l2 geometry override FAILED: cannot mount over $GEOM_MNT"; GEOM_MNT=""; rc=97
		fi
	fi
fi
if [ "$rc" != 0 ]; then
	:
elif [ -x /usr/bin/covert_setrecv ]; then
	/usr/bin/covert_setrecv "$TRIALS" "$DEPTH" "$BIT" "$OFFA" "$OFFB" "$ARENA" 2>&1 || rc=$?
else
	echo "covert_setrecv not in rootfs"; rc=127
fi
[ -n "$GEOM_MNT" ] && umount "$GEOM_MNT"
echo "ASILOMAR-END $NAME rc=$rc"
