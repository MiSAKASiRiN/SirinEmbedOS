#ifndef SRNOS_CAN_ROUTER_LINK_INTERNAL_H
#define SRNOS_CAN_ROUTER_LINK_INTERNAL_H
#include "SirinEmbedOS/Config.h"
#include "SirinEmbedOS/IO/CAN/Controller.h"
#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include "SirinEmbedOS/IO/CAN/FD/CANFD.h"
#ifdef __cplusplus
extern "C" {
#endif
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
typedef bool (*SRNOS_CANRouterLinkMeterRx)(const SRNOS_CANFDFrame *frame, uint32_t now_ms, void *user);
SRNOS_CANFDResult SRNOS_CANRouterLinkBindMeter(uint16_t id, SRNOS_CANRouterLinkMeterRx receive, void *user);
bool SRNOS_CANRouterLinkPrepare(void);
void SRNOS_CANRouterLinkService(uint8_t controller, uint32_t now_ms);
uint32_t SRNOS_CANRouterLinkNextWait(uint8_t controller, uint32_t now_ms);
bool SRNOS_CANRouterLinkReceive(uint8_t controller, const SRNOS_CANFDFrame *frame, uint32_t now_ms);
void SRNOS_CANRouterLinkNoteTxComplete(uint8_t controller);
/* Final admission may zero an isolated grouped slot while preserving peers. */
bool SRNOS_CANRouterLinkFilterTransmitFrame(SRNOS_CANChannel channel, SRNOS_CANFrame *frame);
bool SRNOS_CANRouterLinkOwnsDownstream(SRNOS_CANChannel channel);
bool SRNOS_CANRouterLinkReadyForChannel(SRNOS_CANChannel channel);
bool SRNOS_CANRouterLinkCanTransmitFrame(SRNOS_CANChannel channel, const SRNOS_CANFrame *frame);
void SRNOS_CANRouterLinkObserveClassic(SRNOS_CANChannel channel, const SRNOS_CANFrame *frame, uint32_t now_ms);
#else
static inline bool SRNOS_CANRouterLinkReadyForChannel(SRNOS_CANChannel channel) {
    return channel >= 1u && channel <= SRNOS_CAN_CONTROLLER_COUNT;
}
static inline bool SRNOS_CANRouterLinkFilterTransmitFrame(SRNOS_CANChannel channel, SRNOS_CANFrame *frame) {
    return frame && SRNOS_CANRouterLinkReadyForChannel(channel);
}
static inline bool SRNOS_CANRouterLinkCanTransmitFrame(SRNOS_CANChannel channel, const SRNOS_CANFrame *frame) {
    return frame && SRNOS_CANRouterLinkReadyForChannel(channel);
}
#endif
#ifdef __cplusplus
}
#endif
#endif
