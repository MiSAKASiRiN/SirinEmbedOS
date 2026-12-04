#ifndef SRNOS_VT03_LINK_H
#define SRNOS_VT03_LINK_H
#include "SirinEmbedOS/IO/Serial/Serial.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Shared diagnostics layout. The client reports rc_received and video_received.
 * Peer-only export/UART counters are zero and exporting is false locally.
 * Queued old-session packets are discarded on reset; bytes already on a UART
 * and application handlers already entered cannot be recalled. */
typedef struct {
    uint32_t generation, resets;
    uint32_t rc_forwarded, rc_received, video_forwarded, video_received;
    uint32_t uart_tx_accepted, invalid, dropped, serial_resets;
    SRNOS_SerialPortId port;
    uint8_t available_port_mask;
    bool configured, exporting, ready;
} SRNOS_VT03LinkStatus;
/* Task-only copied diagnostics. False for NULL or outside running tasks.
 * ready reports the local link gate. Peer receiver health is independent. */
bool SRNOS_VT03GetLinkStatus(SRNOS_VT03LinkStatus *out);
#ifdef __cplusplus
}
#endif
#endif
