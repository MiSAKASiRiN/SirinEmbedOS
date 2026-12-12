#ifndef SRNOS_VT03_ROUTER_LINK_H
#define SRNOS_VT03_ROUTER_LINK_H
#include "SirinEmbedOS/IO/Serial/Serial.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Counters describe service admission, not remote execution or UART TC.
 * Queued old-session packets are discarded on reset; bytes already on a UART
 * and application handlers already entered cannot be recalled. */
typedef struct {
    uint32_t generation, resets;
    uint32_t rc_forwarded, rc_received, video_forwarded, video_received;
    uint32_t uart_tx_accepted, invalid, dropped, serial_resets;
    SRNOS_SerialPortId port;
    uint8_t available_port_mask;
    bool configured, exporting, ready;
} SRNOS_VT03RouterLinkStatus;
/* Task-only copied diagnostics. False for NULL or outside running tasks.
 * ready additionally requires the Router UART hardware when read on Router;
 * on MASTER it describes the link gate, not proof of receiver hardware health. */
bool SRNOS_VT03GetRouterLinkStatus(SRNOS_VT03RouterLinkStatus *out);
#ifdef __cplusplus
}
#endif
#endif
