#ifndef SRNOS_CAN_CHANNEL_H
#define SRNOS_CAN_CHANNEL_H

#include <stdbool.h>
#include <stdint.h>

/* Logical handles. Only local 1..4 may index physical controller resources.
 * Remote N always denotes Router physical CAN N, never a compacted ordinal. */
typedef uint8_t SRNOS_CANChannel;
#define SRNOS_CAN_CH_REMOTE1 ((SRNOS_CANChannel)0x81u)
#define SRNOS_CAN_CH_REMOTE2 ((SRNOS_CANChannel)0x82u)
#define SRNOS_CAN_CH_REMOTE3 ((SRNOS_CANChannel)0x83u)
#define SRNOS_CAN_CH_REMOTE4 ((SRNOS_CANChannel)0x84u)

typedef enum { SRNOS_CAN_CHANNEL_LOCAL = 0, SRNOS_CAN_CHANNEL_REMOTE = 1 } SRNOS_CANChannelLocation;
typedef enum {
    SRNOS_CAN_CHANNEL_AVAILABLE = 0,
    SRNOS_CAN_CHANNEL_ROUTER_LINK_RESERVED = 1,
    SRNOS_CAN_CHANNEL_DISABLED = 2
} SRNOS_CANChannelAccess;
typedef struct {
    SRNOS_CANChannelLocation location;
    uint8_t controller;            /* Physical number 1..4 at the indicated endpoint. */
    SRNOS_CANChannelAccess access; /* Registration ownership, not I/O readiness. */
} SRNOS_CANChannelInfo;

#ifdef __cplusplus
extern "C" {
#endif
/* Read-only, nonblocking, no allocation. Valid encodings are 1..4 and 0x81..84.
 * False leaves out unchanged. Remote channels are disabled until master link
 * declaration. No live internal pointer escapes. Task/startup context only. */
bool SRNOS_CANChannelGetInfo(SRNOS_CANChannel channel, SRNOS_CANChannelInfo *out);
#ifdef __cplusplus
}
#endif
#endif
