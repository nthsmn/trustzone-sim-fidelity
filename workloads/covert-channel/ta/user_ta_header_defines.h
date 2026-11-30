#ifndef USER_TA_HEADER_DEFINES_H
#define USER_TA_HEADER_DEFINES_H

#include "include/prime_count_ta.h"

#define TA_UUID PRIME_COUNT_UUID

/* Single instance, single session: the receiver opens exactly one session. */
#define TA_FLAGS TA_FLAG_SINGLE_INSTANCE

#define TA_STACK_SIZE (2 * 1024)

/* The shared buffer is 64 KiB; give the TA heap room to match. */
#define TA_DATA_SIZE (64 * 1024)

#define TA_VERSION "1.0"
#define TA_DESCRIPTION "Prime+Count sender (simulation fidelity study)"

#endif /* USER_TA_HEADER_DEFINES_H */
