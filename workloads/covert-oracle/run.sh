#!/bin/sh
# gem5 occupancy oracle: reads gem5's own L2 statistics (out of band) to check
# that the sender TA's footprint evicts lines in this cache model. Runs the
# receiver with the bit pinned to 0 (control=1) and then with no invoke
# (control=2), with an m5 stats dump after each, so stats.txt holds one block
# per condition. Bit 1's footprint is about 1 KiB, close to no invoke, so the
# difference approximates the bit-0 vs bit-1 contrast. gem5 only.
NAME=covert-oracle
echo "ASILOMAR-BEGIN $NAME"
if [ -x /usr/sbin/tee-supplicant ] && ! pidof tee-supplicant >/dev/null 2>&1; then
	/usr/sbin/tee-supplicant -d /dev/teepriv0 2>&1 || true
	sleep 1
fi
WS=192
N=100
if [ ! -x /usr/bin/m5 ]; then echo "no m5 tool — oracle needs gem5"; echo "ASILOMAR-END $NAME rc=1"; exit 0; fi

m5 --inst resetstats
echo "ORACLE-COND bit0"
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
/usr/bin/covert_recv $WS $N 2 1 2>&1 | grep -E 'COVERT time'
m5 --inst dumpresetstats
echo "ORACLE-COND noinvoke"
/usr/bin/covert_recv $WS $N 2 2 2>&1 | grep -E 'COVERT time'
m5 --inst dumpstats
echo "ASILOMAR-END $NAME rc=0"
