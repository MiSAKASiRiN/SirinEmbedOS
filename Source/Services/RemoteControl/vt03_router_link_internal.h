#ifndef SRNOS_VT03_ROUTER_LINK_INTERNAL_H
#define SRNOS_VT03_ROUTER_LINK_INTERNAL_H
#include "SirinEmbedOS/Services/RemoteControl/Startup.h"
#include "SirinEmbedOS/Services/RemoteControl/VT03/VT03.h"
typedef void (*SRNOS_VT03RouterLinkPublish)(const SRNOS_VT03Dec *,uint32_t received_ms);
bool SRNOS_VT03RouterLinkConfigValid(const SRNOS_RemoteControlConfig *);
bool SRNOS_VT03RouterLinkPrepare(const SRNOS_RemoteControlConfig *,SRNOS_InputSource,
                         SRNOS_VT03RouterLinkPublish);
void SRNOS_VT03RouterLinkStep(uint32_t now_ms);
#endif
