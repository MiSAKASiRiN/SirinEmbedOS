#ifndef SRNOS_INS_ROUTER_LINK_INTERNAL_H
#define SRNOS_INS_ROUTER_LINK_INTERNAL_H
#include "SirinEmbedOS/Services/INS.h"
#include "IO/CAN/RouterLink/router_link_stream_internal.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Explicit 104 B LE codec, no ABI padding or lossy vector quantization. */
bool SRNOS_INSRouterLinkEncode(const SRNOS_INSAttitude *attitude,SRNOS_INSPhase phase,
                        uint8_t out[SRNOS_CAN_ROUTER_LINK_STREAM_BYTES]);
bool SRNOS_INSRouterLinkDecode(const uint8_t in[SRNOS_CAN_ROUTER_LINK_STREAM_BYTES],
                        SRNOS_INSAttitude *attitude,SRNOS_INSPhase *phase);
#ifdef __cplusplus
}
#endif
#endif
