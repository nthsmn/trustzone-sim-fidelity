#!/bin/sh
# Secure-world timing channel: the positive control. A TA compares a guess
# against a secret with a non-constant-time loop, and the normal world tells
# the length of the correct prefix from the duration of the invoke. The leak is
# architectural (instructions executed in the secure world), so a platform with
# no cache model should still reproduce it. Needs the timing TA
# (7c9d1e55-...) in /lib/optee_armtz.
# Env: TT_TRIALS, TT_MAXWORK, TT_WORKS.
NAME=tee-timing
echo "ASILOMAR-BEGIN $NAME"
TRIALS=${TT_TRIALS:-20}
MAXWORK=${TT_MAXWORK:-65536}
rc=0
if [ -x /usr/sbin/tee-supplicant ] && ! pidof tee-supplicant >/dev/null 2>&1; then
	/usr/sbin/tee-supplicant -d /dev/teepriv0 >/dev/null 2>&1 || true
	sleep 1
fi
# Optional idle period before the first secure-world entry (TEE_PRE_SLEEP_MS,
# default 0 = off): a workaround for gem5 O3 runs in which a TEE session opened
# from a busy core does not complete. usleep is preferred because BusyBox sleep
# may not take fractions; the path taken is echoed.
_ms="${TEE_PRE_SLEEP_MS:-0}"
if [ "${_ms}" != "0" ]; then
	if command -v usleep >/dev/null 2>&1; then
		echo "pre-sleep ${_ms}ms via usleep (O3 quiesce)"
		usleep $(( _ms * 1000 ))
	else
		echo "pre-sleep ${_ms}ms -> sleep $(( (_ms + 999) / 1000 ))s (O3 quiesce)"
		sleep $(( (_ms + 999) / 1000 ))
	fi
fi
if [ -x /usr/bin/teetiming ]; then
	/usr/bin/teetiming "$TRIALS" "$MAXWORK" 2>&1 || rc=$?
else
	echo "teetiming not in rootfs"; rc=127
fi
echo "ASILOMAR-END $NAME rc=$rc"
