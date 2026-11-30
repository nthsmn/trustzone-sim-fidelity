#!/bin/sh
# xtest-min: a fixed, trimmed subset of the OP-TEE regression suite, small
# enough to complete on gem5 as well as on silicon. The full suite needs about
# 1100 s of guest time, out of reach of a gem5 timing model; this subset runs in
# about 5 s on a Cortex-A55. Results are those of the subset, not of xtest.
#
#   regression_1001  core self tests
#   regression_1004  TA invocation
#   regression_1005  session lifecycle
#   regression_4001  TEE Internal API crypto (most of the subtests)
#
# Left out: regression_1006 (storage/RPC round trips, slow, and its RPC
# allocation fails on some gem5 configurations) and regression_1013
# (concurrent TAs, resets the i.MX 8M Mini).
#
# The subset is the same on every setup, which is what makes rows comparable.
# XTEST_MIN_ARGS overrides it for experiments; leave it unset for benchmark
# runs. See README.md.
set -e

NAME=xtest-min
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

SUBSET="regression_1001 regression_1004 regression_1005 regression_4001"
ARGS=${XTEST_MIN_ARGS:-$SUBSET}
echo "xtest-min subset: $ARGS"

# On big.LITTLE, pmustat has to be told which cluster's PMU to use (COVERT_CPU),
# or the counts are extrapolated from the little time the events were
# scheduled (large mult in its output).
PMU_PIN=""
[ -n "$COVERT_CPU" ] && PMU_PIN="-c $COVERT_CPU"

# XTEST_NO_PMU runs the subset without the PMU meter, for setups whose PMU
# model cannot serve it. The row then has no counters.
# XTEST_PMU_EVENTS replaces pmustat's eight-event default. A Cortex-A53 has a
# cycle counter plus six programmable counters, so the default multiplexes;
# 0x11,0x08,0x03,0x01,0x17,0x10 fits exactly (mult=1.00) and stays within the
# counters gem5 implements.
PMU_EV=""
[ -n "$XTEST_PMU_EVENTS" ] && PMU_EV="-e $XTEST_PMU_EVENTS"

rc=0
if [ -x /usr/bin/pmustat ] && [ -z "$XTEST_NO_PMU" ]; then
	/usr/bin/pmustat $PMU_PIN $PMU_EV -- xtest $ARGS 2>&1 || rc=$?
else
	echo "no pmustat: running xtest bare"
	xtest $ARGS 2>&1 || rc=$?
fi

echo "ASILOMAR-END $NAME rc=$rc"
