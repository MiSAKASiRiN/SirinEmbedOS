#ifndef SRNOS_CAN_CHANNEL_INTERNAL_H
#define SRNOS_CAN_CHANNEL_INTERNAL_H
#include "SirinEmbedOS/IO/CAN/Link.h"
#include "SirinEmbedOS/IO/CAN/Controller.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Returns zero or a Classic CAN API error; does not allocate or bind hardware. */
int SRNOS_CANChannelCheckClassic(SRNOS_CANChannel channel, bool adapter);
bool SRNOS_CANChannelIsRemote(SRNOS_CANChannel channel);
bool SRNOS_CANChannelIsLink(SRNOS_CANChannel channel);
const SRNOS_CANLinkConfig *SRNOS_CANLinkDeclaredConfig(void);
bool SRNOS_CANLinkControllersValid(const SRNOS_CANControllerConfig configs[SRNOS_CAN_CONTROLLER_COUNT]);
#ifdef __cplusplus
}
#endif
#endif
