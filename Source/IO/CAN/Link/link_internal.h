#ifndef SRNOS_CAN_LINK_INTERNAL_H
#define SRNOS_CAN_LINK_INTERNAL_H
#include "SirinEmbedOS/IO/CAN/Link.h"
#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include "SirinEmbedOS/IO/CAN/FD/CANFD.h"
#ifdef __cplusplus
extern "C" {
#endif
bool SRNOS_CANLinkPrepare(void);
void SRNOS_CANLinkService(uint8_t controller, uint32_t now_ms);
uint32_t SRNOS_CANLinkNextWait(uint8_t controller, uint32_t now_ms);
bool SRNOS_CANLinkReceive(uint8_t controller, const SRNOS_CANFDFrame *frame, uint32_t now_ms);
void SRNOS_CANLinkNoteTxComplete(uint8_t controller);
bool SRNOS_CANLinkReadyForChannel(SRNOS_CANChannel channel);
#ifdef __cplusplus
}
#endif
#endif
