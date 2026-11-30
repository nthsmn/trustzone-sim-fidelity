/*
 * Secure-world timing-channel TA.
 *
 * The leak is architectural: the secret-dependent quantity is the number of
 * instructions the secure world executes, not the state it leaves in a cache.
 * A platform that executes the right instructions and advances its clock in
 * proportion reproduces it whatever its cache model, which makes this the
 * positive control for the cache channels.
 *
 *   TA_CMD_TIMING_SPIN  spins a caller-chosen number of iterations, nothing
 *                       secret-dependent. The instrument check: it yields the
 *                       slope of normal-world ticks per secure-world iteration,
 *                       so a null channel cannot be confused with a dead clock.
 *   TA_CMD_TIMING_PIN   the channel: a byte-by-byte comparison with an early
 *                       exit that charges `work` iterations per matched byte,
 *                       so the invoke time grows with the correct prefix.
 *
 * The return code is always TEE_SUCCESS, so time is the only channel. The work
 * per matched byte is a parameter because a bare compare of a few bytes is lost
 * in world-switch noise on every platform; sweeping it measures the smallest
 * secret-dependent workload the normal world can still resolve.
 */
#include <tee_internal_api.h>
#include <tee_internal_api_extensions.h>
#include "include/timing_ta.h"

/* The secret. The probe (teetiming.c) embeds a copy to build guesses with a
 * known correct prefix. */
static const uint8_t kSecret[] = { 0x5a, 0x17, 0xc3, 0x2e,
				   0x9b, 0x40, 0xd8, 0x61 };
#define SECRET_LEN ((uint32_t)sizeof(kSecret))

/* Deterministic busy work. `volatile` forces the accumulator to memory on each
 * iteration, so the loop cannot be folded away and its cost depends only on n. */
static void Spin(uint32_t n)
{
	volatile uint32_t acc = 0;
	uint32_t i;

	for (i = 0; i < n; i++)
		acc += i;

	__asm__ volatile("" : : "r"(acc) : "memory");
}

TEE_Result TA_CreateEntryPoint(void)
{
	return TEE_SUCCESS;
}

void TA_DestroyEntryPoint(void)
{
}

TEE_Result TA_OpenSessionEntryPoint(uint32_t ptypes, TEE_Param params[4],
				    void **sess)
{
	(void)ptypes;
	(void)params;
	(void)sess;
	return TEE_SUCCESS;
}

void TA_CloseSessionEntryPoint(void *sess)
{
	(void)sess;
}

TEE_Result TA_InvokeCommandEntryPoint(void *sess, uint32_t cmd, uint32_t ptypes,
				      TEE_Param params[4])
{
	(void)sess;
	(void)ptypes;

	switch (cmd) {
	case TA_CMD_TIMING_INFO:
		/* The length only, never the value. */
		params[0].value.a = SECRET_LEN;
		params[0].value.b = 0;
		return TEE_SUCCESS;

	case TA_CMD_TIMING_SPIN: {
		uint32_t iters = params[0].value.a;

		__asm__ volatile("dsb sy" ::: "memory");
		__asm__ volatile("isb");
		Spin(iters);
		__asm__ volatile("dsb sy" ::: "memory");
		__asm__ volatile("isb");
		return TEE_SUCCESS;
	}

	case TA_CMD_TIMING_PIN: {
		uint32_t work = params[0].value.a;
		uint32_t len  = params[0].value.b;
		const uint8_t *guess = params[2].memref.buffer;
		uint32_t i;

		if (!guess)
			return TEE_SUCCESS;          /* no oracle here either */
		if (len > TIMING_SECRET_MAXLEN)
			len = TIMING_SECRET_MAXLEN;
		if (len > SECRET_LEN)
			len = SECRET_LEN;

		__asm__ volatile("dsb sy" ::: "memory");
		__asm__ volatile("isb");

		/* The vulnerable comparison. An explicit loop with a break, so
		 * the compiler cannot turn it into a constant-time memcmp. */
		for (i = 0; i < len; i++) {
			if (guess[i] != kSecret[i])
				break;
			Spin(work);
		}

		__asm__ volatile("dsb sy" ::: "memory");
		__asm__ volatile("isb");

		/* Constant return code: only the duration leaks. */
		return TEE_SUCCESS;
	}

	default:
		return TEE_ERROR_NOT_SUPPORTED;
	}
}
