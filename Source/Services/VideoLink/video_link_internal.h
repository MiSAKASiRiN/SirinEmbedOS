#pragma once
#include "SirinEmbedOS/IO/Serial/Serial.h"
bool SRNOS_VideoLinkSerialConfigValid(const SRNOS_SerialConfig *);
bool SRNOS_VideoLinkPrepare(SRNOS_SerialChannel *);
/* Startup-only alternative to a local Serial endpoint. The callback copies a
 * complete A5 frame without blocking; OK means accepted, not peer delivery. */
typedef SRNOS_SerialStatus (*SRNOS_VideoLinkRemoteSend)(const uint8_t *,size_t);
bool SRNOS_VideoLinkPrepareRemote(SRNOS_VideoLinkRemoteSend);
/* InputIO-only: discard session-owned work, retaining application telemetry. */
void SRNOS_VideoLinkResetRemote(void);
void SRNOS_VideoLinkFreeze(void);
void SRNOS_VideoLinkOnFrame(uint16_t command,const uint8_t *data,uint16_t length,uint8_t sequence,void *user);
void SRNOS_VideoLinkOnFrameAt(uint16_t command,const uint8_t *data,uint16_t length,
    uint8_t sequence,void *user,uint32_t received_ms);
void SRNOS_VideoLinkStep(uint32_t now_ms);
