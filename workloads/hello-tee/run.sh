#!/bin/sh
# hello-tee: OP-TEE smoke test (hello-world TA, then a short xtest slice).
# The ASILOMAR-BEGIN / ASILOMAR-END markers bound the region the harness reads.
set -e

NAME=hello-tee
echo "ASILOMAR-BEGIN $NAME"

# Start the TEE client daemon if it is not running.
if [ -x /usr/sbin/tee-supplicant ] && ! pidof tee-supplicant >/dev/null 2>&1; then
	/usr/sbin/tee-supplicant -d /dev/teepriv0 2>&1 || true
	sleep 1
fi

rc=0
# 1. Hello-world TA: the normal world asks the secure world to increment 42.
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
optee_example_hello_world 2>&1 || rc=$?

# 2. A short xtest slice with real TA round trips.
xtest 1001 1004 2>&1 || rc=$?

echo "ASILOMAR-END $NAME rc=$rc"
