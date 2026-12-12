#ifndef SRNOS_VT03_LINK_INTERNAL_H
#define SRNOS_VT03_LINK_INTERNAL_H
#include "SirinEmbedOS/Services/RemoteControl/Startup.h"
#include "SirinEmbedOS/Services/RemoteControl/VT03/VT03.h"
typedef void (*SRNOS_VT03LinkPublish)(const SRNOS_VT03Dec *,uint32_t received_ms);
bool SRNOS_VT03LinkConfigValid(const SRNOS_RemoteControlConfig *);
bool SRNOS_VT03LinkPrepare(const SRNOS_RemoteControlConfig *,SRNOS_InputSource,
                         SRNOS_VT03LinkPublish);
void SRNOS_VT03LinkStep(uint32_t now_ms);
#endif
