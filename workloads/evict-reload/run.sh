#!/bin/sh
# Evict+Reload: the single-line channel without a cache-maintenance
# instruction. Same geometry, probe, timer and statistics as flush-reload; the
# line is removed by capacity pressure and not by DC CIVAC. The pair separates
# "the maintenance op has no effect" from "an absent line costs nothing".
# Needs no TEE.
# Env: ER_BITS, ER_LINES, ER_SEED, ER_THRASH_KIB, ER_STRIDE.
#
# ER_STRIDE defaults to 4096, the layout flush-reload and the covert receivers
# use. At stride S the target lines reach only L2_sets / (S/64) distinct sets,
# so the probe works only while
#
#     ER_LINES <= sets_touched x ways
#
# Beyond that the target lines evict each other and evict_works reads 0 on a
# sound cache. Example: a 128 KiB 4-way L2 at a 4096 B stride offers 8 x 4 = 32
# slots, fewer than the default 64 lines; a 512 KiB 16-way L2 offers 128.
# Check this before reading a null as a property of the platform.
NAME=evict-reload
echo "ASILOMAR-BEGIN $NAME"
BITS=${ER_BITS:-200}
LINES=${ER_LINES:-64}
SEED=${ER_SEED:-12345}
rc=0
if [ -x /usr/bin/evictreload ]; then
	ER_STRIDE=${ER_STRIDE:-4096} ER_THRASH_KIB=${ER_THRASH_KIB:-2048} /usr/bin/evictreload "$BITS" "$LINES" "$SEED" 2>&1 || rc=$?
else
	echo "evictreload not in rootfs"; rc=127
fi
echo "ASILOMAR-END $NAME rc=$rc"
