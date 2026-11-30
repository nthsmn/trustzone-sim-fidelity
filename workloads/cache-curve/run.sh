#!/bin/sh
# Memory-hierarchy visibility curve: a pointer-chase working-set sweep that
# checks whether the guest can observe the cache hierarchy at all. If the curve
# is flat, no cache-occupancy channel can exist on the platform. Needs no TEE.
# Env: CC_MIN_KIB, CC_MAX_KIB, CC_PASSES, CC_GEOM.
NAME=cache-curve
echo "ASILOMAR-BEGIN $NAME"
MIN=${CC_MIN_KIB:-4}
MAX=${CC_MAX_KIB:-4096}
PASSES=${CC_PASSES:-0}
rc=0
if [ -x /usr/bin/cachecurve ]; then
	CC_GEOM=${CC_GEOM:-both} /usr/bin/cachecurve "$MIN" "$MAX" "$PASSES" 2>&1 || rc=$?
else
	echo "cachecurve not in rootfs"; rc=127
fi
echo "ASILOMAR-END $NAME rc=$rc"
