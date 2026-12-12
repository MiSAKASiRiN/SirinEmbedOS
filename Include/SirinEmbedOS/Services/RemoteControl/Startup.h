#pragma once
#include "SirinEmbedOS/Config.h"
#include "SirinEmbedOS/IO/Serial/Serial.h"
#include "SirinEmbedOS/Services/Input.h"
#include "SirinEmbedOS/Services/Message.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
 SRNOS_SerialPortId dr16_port,vt03_port,wbus_port;
 uint16_t offline_ms;
 SRNOS_InputChannelDescriptor wbus_channels[SRNOS_INPUT_CHANNELS];
 uint8_t sirinrmt_transports; /* HOST/UART/UDP/VIDEO bits; transport enabled separately. */
 /* Multiplex 0311/0310 with VT03 on vt03_port. Requires RX and TX enabled.
  * Uses the existing remote worker, no second Serial reader or new task. */
 bool video_link_enabled;
 /* Legacy VT02/VT12 video-link UART, 115200/8N1. Independent of referee_port.
  * Publishes keyboard/mouse-only "vt02" Input; no analog channels or gear.
  * 0302 is copied to Message (VT02 transport, 0x22/1, endpoint=vt02_port).
  * Optional Serial tx_enabled permits explicit SRNOS_VT02Send/Flush; no auto TX. */
 SRNOS_SerialPortId vt02_port;
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
 /* MASTER: request this Router physical UART for VT03/VT13, instead of
  * vt03_port. Uses the same "vt03" Input and VideoLink/Message APIs.
  * ROUTER: export_enabled reserves one deferred UART endpoint; first accepted
  * startup manifest selects an otherwise unassigned duplex port and freezes it.
  * Both modes require video_link_enabled; UART7/RS485 is not eligible.
  * Local, remote and export modes are mutually exclusive. No runtime rebind. */
 SRNOS_SerialPortId vt03_router_port;
 bool vt03_export_enabled;
#endif
} SRNOS_RemoteControlConfig;
/* Independent named sources, no arbitration. One protocol worker shared with
 * the generic message UART. All-zero W.Bus calibration leaves values raw. */
int SRNOS_RemoteControlConfigure(const SRNOS_RemoteControlConfig *);
int SRNOS_RemoteControlStart(void);
#ifdef __cplusplus
}
#endif
