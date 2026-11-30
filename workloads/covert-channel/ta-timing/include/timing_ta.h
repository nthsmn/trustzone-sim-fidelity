#ifndef TIMING_TA_H
#define TIMING_TA_H

/*
 * Secure-world timing-channel TA: UUID and command IDs. The UUID differs from
 * the Prime+Count sender's (9b31f7aa-...) so both TAs can be installed in
 * /lib/optee_armtz at once.
 */

#define TIMING_TA_UUID \
	{ \
		0x7c9d1e55, 0x4b3a, 0x4f27, \
		{ 0x9e, 0x11, 0xaa, 0x00, 0x99, 0x88, 0x77, 0x66 } \
	}

/* Calibration: spin exactly params[0].value.a iterations, nothing secret-
 * dependent. Gives the slope of observed invoke time against secure-world work. */
#define TA_CMD_TIMING_SPIN  0

/* The channel: non-constant-time comparison of a guess against a secret held
 * in the secure world. params[0].value.a = work iterations per matched byte,
 * params[0].value.b = guess length, params[2].memref = the guess. Always
 * returns TEE_SUCCESS. */
#define TA_CMD_TIMING_PIN   1

/* Report the secret length (never its value), so the attacker need not
 * hardcode it. */
#define TA_CMD_TIMING_INFO  2

#define TIMING_SECRET_MAXLEN 16

#endif /* TIMING_TA_H */
