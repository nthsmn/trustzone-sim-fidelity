#!/bin/sh
# Flush+Reload: the single-line cache channel. Attacker and victim are the same
# normal-world process, so it needs no TEE and runs on every setup. The
# flush_works gate must pass before the accuracy means anything.
# Env: FR_BITS, FR_LINES, FR_SEED.
NAME=flush-reload
echo "ASILOMAR-BEGIN $NAME"
BITS=${FR_BITS:-200}
LINES=${FR_LINES:-64}
SEED=${FR_SEED:-12345}
rc=0
if [ -x /usr/bin/flushreload ]; then
	/usr/bin/flushreload "$BITS" "$LINES" "$SEED" 2>&1 || rc=$?
else
	echo "flushreload not in rootfs"; rc=127
fi
echo "ASILOMAR-END $NAME rc=$rc"
