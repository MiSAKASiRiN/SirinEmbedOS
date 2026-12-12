#ifndef SRNOS_CAN_CHANNEL_INTERNAL_H
#define SRNOS_CAN_CHANNEL_INTERNAL_H
#include "SirinEmbedOS/Config.h"
#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#include "SirinEmbedOS/IO/CAN/Controller.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Returns zero or a Classic CAN API error; does not allocate or bind hardware. */
int SRNOS_CANChannelCheckClassic(SRNOS_CANChannel channel, bool adapter);
bool SRNOS_CANChannelIsRemote(SRNOS_CANChannel channel);
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
bool SRNOS_CANChannelIsRouterLink(SRNOS_CANChannel channel);
const SRNOS_CANRouterLinkConfig *SRNOS_CANRouterLinkDeclaredConfig(void);
bool SRNOS_CANRouterLinkControllersValid(const SRNOS_CANControllerConfig configs[SRNOS_CAN_CONTROLLER_COUNT]);
#else
static inline bool SRNOS_CANChannelIsRouterLink(SRNOS_CANChannel channel) {
    (void)channel;
    return false;
}
static inline bool SRNOS_CANRouterLinkControllersValid(const SRNOS_CANControllerConfig *configs) {
    return configs != 0;
}
#endif
#ifdef __cplusplus
}
#endif
#endif
