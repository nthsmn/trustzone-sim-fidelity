#!/bin/sh
# Shared line: a normal-world Evict+Reload recovers whether the secure-world TA
# read a given line of the shared memref.
#
# The probe measures residency, where Prime+Count (covert-channel) measures
# occupancy. It uses the unmodified Prime+Count sender TA, which reads about
# 64 KiB of the shared buffer for bit 0 and about 1 KiB for bit 1, so a probe
# window at 32 KiB is inside bit 0's footprint and outside bit 1's.
#
# The threat model is weaker than Prime+Count's: the worlds must share a
# buffer. A normal-world sender is at least as strong, so a positive result is
# not specific to TrustZone.
#
# Gates, to be read before the main row. Both must be near 50 %:
#   ctrl_outside_acc   probe window outside both footprints. Otherwise the
#                      signal is the invoke disturbing the cache as a whole,
#                      not the TA's reads.
#   ctrl_noinvoke_acc  TA never invoked.
#
# Env: SL_OFF, SL_CTRL_OFF, SL_NPROBE, SL_STRIDE, SL_SHM_KIB, SL_THRASH_KIB,
# SL_TRIALS, SL_SEED, SL_ARM, SL_PRE_SLEEP_MS, SL_PRE_SLEEP_SKIP_FIRST.
NAME=covert-shmline
echo "ASILOMAR-BEGIN $NAME"
OFF=${SL_OFF:-32768}
TRIALS=${SL_TRIALS:-200}
rc=0
# Optional idle period before each arm (SL_PRE_SLEEP_MS or TEE_PRE_SLEEP_MS,
# default 0 = off): a workaround for gem5 O3 runs in which a TEE session opened
# right after heavy normal-world cache activity does not complete. Every arm
# opens its own session, so the pause precedes each of them.
# SL_PRE_SLEEP_SKIP_FIRST=1 leaves the first arm untouched.
_arm=0
_slp() {
	_arm=$(( _arm + 1 ))
	_ms="${SL_PRE_SLEEP_MS:-${TEE_PRE_SLEEP_MS:-0}}"
	[ "${_ms}" = "0" ] && return 0
	if [ "${SL_PRE_SLEEP_SKIP_FIRST:-0}" = "1" ] && [ "${_arm}" = "1" ]; then
		echo "pre-sleep SKIPPED for arm 1 (SL_PRE_SLEEP_SKIP_FIRST=1)"
		return 0
	fi
	if command -v usleep >/dev/null 2>&1; then
		echo "pre-sleep ${_ms}ms via usleep (O3 quiesce)"
		usleep $(( _ms * 1000 ))
	else
		echo "pre-sleep $(( (_ms + 999) / 1000 ))s via sleep (O3 quiesce)"
		sleep $(( (_ms + 999) / 1000 ))
	fi
}

# SL_ARM selects the arm(s) to run: all (default) | main | outside | noinvoke.
# Each arm is its own process. Running one arm per gem5 restore gives every arm
# the first session of a boot, which helps where a second session open in the
# same boot hangs (gem5 O3). Elsewhere leave it at "all".
ARM="${SL_ARM:-all}"
_want() { [ "${ARM}" = "all" ] || [ "${ARM}" = "$1" ]; }

if [ -x /usr/bin/shmline ]; then
	# main row
	if _want main; then
	_slp
	SL_OFF="$OFF" SL_TRIALS="$TRIALS" SL_CONTROL=0 /usr/bin/shmline a3 2>&1 || rc=$?
	fi
	# gate 1: probe outside both footprints (same memref, same invoke cost)
	if _want outside; then
	_slp
	echo "--- control: outside both footprints ---"
	SL_OFF="${SL_CTRL_OFF:-200704}" SL_TRIALS="$TRIALS" SL_CONTROL=0 \
		/usr/bin/shmline a3 2>&1 | sed 's/^SL /SL_CTRL_OUTSIDE /' || rc=$?
	fi
	# gate 2: never invoke the TA
	if _want noinvoke; then
	_slp
	echo "--- control: no invoke ---"
	SL_OFF="$OFF" SL_TRIALS="$TRIALS" SL_CONTROL=2 \
		/usr/bin/shmline a3 2>&1 | sed 's/^SL /SL_CTRL_NOINVOKE /' || rc=$?
	fi
else
	echo "shmline not in rootfs"; rc=127
fi
echo "ASILOMAR-END $NAME rc=$rc"
