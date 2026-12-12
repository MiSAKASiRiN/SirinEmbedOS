#ifndef SRNOS_INS_LINK_INTERNAL_H
#define SRNOS_INS_LINK_INTERNAL_H
#include "SirinEmbedOS/Services/INS.h"
#include "IO/CAN/Link/link_stream_internal.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Explicit 104 B LE codec, no ABI padding or lossy vector quantization. */
bool SRNOS_INSLinkEncode(const SRNOS_INSAttitude *attitude,SRNOS_INSPhase phase,
                        uint8_t out[SRNOS_CAN_LINK_STREAM_BYTES]);
bool SRNOS_INSLinkDecode(const uint8_t in[SRNOS_CAN_LINK_STREAM_BYTES],
                        SRNOS_INSAttitude *attitude,SRNOS_INSPhase *phase);
#ifdef __cplusplus
}
#endif
#endif
