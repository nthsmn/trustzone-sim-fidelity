#ifndef USER_TA_HEADER_DEFINES_H
#define USER_TA_HEADER_DEFINES_H

#include "include/timing_ta.h"

#define TA_UUID TIMING_TA_UUID

#define TA_FLAGS TA_FLAG_SINGLE_INSTANCE

#define TA_STACK_SIZE (2 * 1024)
#define TA_DATA_SIZE (32 * 1024)

#define TA_VERSION "1.0"
#define TA_DESCRIPTION "Secure-world timing channel (simulation fidelity study)"

#endif /* USER_TA_HEADER_DEFINES_H */
