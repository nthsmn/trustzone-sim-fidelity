#ifndef PRIME_COUNT_TA_H
#define PRIME_COUNT_TA_H

/*
 * Prime+Count sender TA: UUID and command IDs shared with the normal-world
 * receivers. The protocol follows Cho et al., "Prime+Count: Novel Cross-world
 * Covert Channels on ARM TrustZone" (ACSAC 2018).
 */

#define PRIME_COUNT_UUID \
	{ \
		0x9b31f7aa, 0x32c2, 0x4d27, \
		{ 0xa2, 0x71, 0x55, 0x11, 0x00, 0x22, 0x33, 0x44 } \
	}

#define TA_CMD_INIT         0
#define TA_CMD_REGISTER_BUF 1
#define TA_CMD_ATTACK       2
#define TA_CMD_EXIT         3

#endif /* PRIME_COUNT_TA_H */
