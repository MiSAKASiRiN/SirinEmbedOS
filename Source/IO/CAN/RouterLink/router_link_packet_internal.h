#ifndef SRNOS_CAN_ROUTER_LINK_PACKET_INTERNAL_H
#define SRNOS_CAN_ROUTER_LINK_PACKET_INTERNAL_H
#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#ifdef __cplusplus
extern "C" {
#endif
/* One fixed protocol endpoint. IO preserves complete packets; InputIO owns
 * VT framing, input publication, Message dispatch and physical UART writes. */
#define SRNOS_CAN_ROUTER_LINK_PACKET_VT03 1u
#define SRNOS_CAN_ROUTER_LINK_PACKET_DUPLEX 3u
#define SRNOS_CAN_ROUTER_LINK_PACKET_MAX_BYTES 309u
#define SRNOS_CAN_ROUTER_LINK_PACKET_QUEUE_DEPTH 4u
#define SRNOS_CAN_ROUTER_LINK_PACKET_MAX_AGE_MS 50u
typedef struct {
    uint8_t kind, requested_port, available_port_mask, flags;
} SRNOS_CANRouterLinkPacketBinding;
typedef enum {
    SRNOS_CAN_ROUTER_LINK_PACKET_OK=0,
    SRNOS_CAN_ROUTER_LINK_PACKET_FULL=-1,
    SRNOS_CAN_ROUTER_LINK_PACKET_NOT_READY=-2,
    SRNOS_CAN_ROUTER_LINK_PACKET_INVALID=-3,
    SRNOS_CAN_ROUTER_LINK_PACKET_EMPTY=-4
} SRNOS_CANRouterLinkPacketResult;
typedef struct {
    uint64_t session;
    uint32_t generation, age_ms;
    uint16_t sequence;
    uint8_t port;
    uint32_t received_ms;
} SRNOS_CANRouterLinkPacketContext;
/* Startup-only, copies the binding, no I/O/allocation. MASTER requests one
 * Router physical port (1..5), ROUTER offers physical-port mask bits 0..4;
 * the opposite field is zero. UART7 (bit 2) is excluded from this duplex
 * protocol. Both directions are required. The first committed map selects
 * the port permanently; the service owns pre-reservation and UART activation. */
bool SRNOS_CANRouterLinkBindPacket(const SRNOS_CANRouterLinkPacketBinding *binding);
/* Task-only, zero wait. OK copies the whole packet into a bounded TX FIFO;
 * it is not peer delivery or UART completion. FULL leaves the FIFO unchanged.
 * Expired/lost fragments are not retried and old sessions are never replayed. */
SRNOS_CANRouterLinkPacketResult SRNOS_CANRouterLinkPacketWrite(const uint8_t *payload, uint16_t length);
/* Task-only, zero wait. OK copies one complete current-session packet and its
 * age (sender queue + receiver processing/queue, not a wire-time measurement).
 * received_ms is the local SRNOS_TimeMs() estimate formed with the same clock
 * sample as age_ms. Consumers must use it rather than an earlier service time
 * minus age_ms; reading a packet does not refresh its source age.
 * A too-small buffer leaves the packet queued. EMPTY follows stale-head purge.
 * Callers must check context generation at their service boundary as well. */
SRNOS_CANRouterLinkPacketResult SRNOS_CANRouterLinkPacketRead(uint8_t *payload, uint16_t capacity,
    uint16_t *length, SRNOS_CANRouterLinkPacketContext *context);
#ifdef __cplusplus
}
#endif
#endif
