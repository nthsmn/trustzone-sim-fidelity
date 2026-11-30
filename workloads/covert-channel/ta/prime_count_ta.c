/*
 * Prime+Count sender TA (secure world), after Cho et al., "Prime+Count: Novel
 * Cross-world Covert Channels on ARM TrustZone" (ACSAC 2018).
 *
 * On TA_CMD_ATTACK the TA reads a large or a small footprint of the shared
 * buffer, depending on the transmitted bit:
 *   bit 0 -> Attack(4):  4096 reads, one byte every 16 -> 64 KiB span, 1024 lines
 *   bit 1 -> Attack(16):   64 reads, one byte every 16 ->  1 KiB span,   16 lines
 * The normal-world receiver primes an L2-sized working set, invokes this TA and
 * counts L2 refills; bit 0's larger footprint evicts more of the primed lines.
 * The TA only chooses a footprint; the cache geometry belongs to the platform.
 */
#include <tee_internal_api.h>
#include <tee_internal_api_extensions.h>
#include "include/prime_count_ta.h"

struct ta_context {
	uint32_t ways;
	uint32_t way_size;
	uint32_t line_size;
	uint8_t *buffer;
};

static struct ta_context ctx;

/* Read the footprint selected by `size`. Reads only: writes would dirty the
 * lines and change writeback behaviour. `dummy` is fenced so the compiler
 * cannot elide the loop. */
static void Attack(uint32_t size)
{
	uint32_t i;
	volatile uint32_t dummy = 0;

	if (!ctx.buffer)
		return;

	if (size == 4) {
		for (i = 0; i < 4096; i++)
			dummy += ctx.buffer[i * 16];
	} else {
		for (i = 0; i < 64; i++)
			dummy += ctx.buffer[i * 16];
	}

	asm volatile("" : : "r"(dummy) : "memory");
}

TEE_Result TA_CreateEntryPoint(void)
{
	ctx.buffer = NULL;
	ctx.ways = 0;
	ctx.way_size = 0;
	ctx.line_size = 0;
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

	switch (cmd) {
	case TA_CMD_INIT:
		ctx.ways = params[0].value.a;
		ctx.way_size = params[0].value.b;
		ctx.line_size = params[1].value.a;
		ctx.buffer = params[2].memref.buffer;
		if (!ctx.buffer) {
			EMSG("Prime+Count TA: buffer not allocated");
			return TEE_ERROR_OUT_OF_MEMORY;
		}
		return TEE_SUCCESS;

	case TA_CMD_ATTACK: {
		uint32_t exp = TEE_PARAM_TYPES(TEE_PARAM_TYPE_VALUE_INPUT,
					       TEE_PARAM_TYPE_NONE,
					       TEE_PARAM_TYPE_MEMREF_INOUT,
					       TEE_PARAM_TYPE_NONE);
		uint32_t bit;
		size_t size_buf;

		if (ptypes != exp)
			return TEE_ERROR_BAD_PARAMETERS;

		bit = params[0].value.a;
		ctx.buffer = params[2].memref.buffer;
		size_buf = params[2].memref.size;
		if (!ctx.buffer || size_buf < sizeof(uint32_t))
			return TEE_ERROR_BAD_PARAMETERS;

		asm volatile("dsb sy");
		asm volatile("isb");
		if (bit == 0)
			Attack(4);
		else
			Attack(16);
		asm volatile("dsb sy" ::: "memory");
		asm volatile("isb");
		return TEE_SUCCESS;
	}

	default:
		return TEE_ERROR_NOT_SUPPORTED;
	}
}
