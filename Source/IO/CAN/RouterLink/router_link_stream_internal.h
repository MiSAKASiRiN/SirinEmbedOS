#ifndef SRNOS_CAN_ROUTER_LINK_STREAM_INTERNAL_H
#define SRNOS_CAN_ROUTER_LINK_STREAM_INTERNAL_H
#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Fixed INS bridge, installed by kernel startup. IO owns only the bounded
 * transport; the service owns the 104-byte codec and attitude semantics. */
#define SRNOS_CAN_ROUTER_LINK_STREAM_ATTITUDE 1u
#define SRNOS_CAN_ROUTER_LINK_STREAM_BYTES 104u
typedef struct {
    uint64_t session, received_us;
    uint32_t generation;
    int32_t remote_clock_offset_us;
    uint32_t uncertainty_us;
    uint32_t payload_crc;
    bool clock_synchronized;
} SRNOS_CANRouterLinkStreamContext;
typedef struct {
    uint8_t kind;
    uint16_t requested_period_ms; /* MASTER: zero means not requested. */
    bool available; /* ROUTER: fixed local producer enabled. */
    bool (*capture)(uint8_t payload[SRNOS_CAN_ROUTER_LINK_STREAM_BYTES]);
    void (*receive)(const uint8_t payload[SRNOS_CAN_ROUTER_LINK_STREAM_BYTES],
                    const SRNOS_CANRouterLinkStreamContext *context);
    void (*reset)(uint32_t generation);
} SRNOS_CANRouterLinkStreamBinding;
/* Startup-only. Copies the binding; callback storage/code must remain valid.
 * One fixed stream; no allocation, thread or application plugin registry. */
bool SRNOS_CANRouterLinkBindStream(const SRNOS_CANRouterLinkStreamBinding *binding);
#ifdef __cplusplus
}
#endif
#endif
