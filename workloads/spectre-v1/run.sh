#!/bin/sh
# Spectre v1 (bounds-check bypass): the speculation channel. Needs no TEE.
# Gates, to be read before the result:
#   readout_works=0  the cache readout is dead here: the verdict is
#                    UNANSWERABLE, not a negative.
#   evict_mode       "flush" means the speculation window was widened as the
#                    attack requires. A "thrash" row did not mount the attack
#                    under its precondition and is not a negative result.
# Env: SP_LEN, SP_TRIES, SP_EVICT, SP_THRASH_KIB.
NAME=spectre-v1
echo "ASILOMAR-BEGIN $NAME"
LEN=${SP_LEN:-8}
# Eviction is forced to "flush" and SP_TRIES defaults to 2000. With auto
# calibration and few tries the probe can settle on evict_mode=thrash and
# report NO_TRANSIENT_LEAK on a core that leaks. Recovery is not monotonic in
# the number of tries, and very large values can kill the readout itself.
TRIES=${SP_TRIES:-2000}
SP_EVICT=${SP_EVICT:-flush}
export SP_EVICT
rc=0
if [ -x /usr/bin/spectrev1 ]; then
	/usr/bin/spectrev1 "$LEN" "$TRIES" 2>&1 || rc=$?
else
	echo "spectrev1 not in rootfs"; rc=127
fi
echo "ASILOMAR-END $NAME rc=$rc"
