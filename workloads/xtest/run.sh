#!/bin/sh
# xtest: the OP-TEE regression suite under the pmustat PMU meter.
# Env: XTEST_ARGS (default: the full suite), COVERT_CPU.
# Keep this script small: the gem5 cold-boot path inlines it into an initramfs
# padded to a fixed size.
set -e

NAME=xtest
echo "ASILOMAR-BEGIN $NAME"

if [ -x /usr/sbin/tee-supplicant ] && ! pidof tee-supplicant >/dev/null 2>&1; then
	/usr/sbin/tee-supplicant -d /dev/teepriv0 2>&1 || true
	sleep 1
fi

if ! command -v xtest >/dev/null 2>&1; then
	echo "xtest not found on this target"
	echo "ASILOMAR-END $NAME rc=127"
	exit 0
fi

XTEST_ARGS=${XTEST_ARGS:-}

# Bracket the run with gem5 stats resets/dumps (skipped where m5 is absent).
HAVE_M5=0
[ -x /usr/bin/m5 ] && HAVE_M5=1
[ "$HAVE_M5" = "1" ] && m5 --inst resetstats 2>/dev/null || true

# On big.LITTLE, pmustat has to be told which cluster to measure. Otherwise it
# uses the PMU of the core it starts on, and if xtest runs on the other cluster
# the events are hardly ever scheduled and the counts are extrapolations (large
# mult), with no error reported. COVERT_CPU is the setup's choice of cluster.
PMU_PIN=""
[ -n "$COVERT_CPU" ] && PMU_PIN="-c $COVERT_CPU"

rc=0
if [ -x /usr/bin/pmustat ]; then
	/usr/bin/pmustat $PMU_PIN -- xtest $XTEST_ARGS 2>&1 || rc=$?
else
	echo "no pmustat: running xtest bare"
	xtest $XTEST_ARGS 2>&1 || rc=$?
fi

[ "$HAVE_M5" = "1" ] && m5 --inst dumpstats 2>/dev/null || true

echo "ASILOMAR-END $NAME rc=$rc"
