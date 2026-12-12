#pragma once
#include "SirinEmbedOS/IO/Serial/Serial.h"
/* Public IDs retain NONE=0. Only actual ports own channels and DMA storage. */
#define SRNOS_SERIAL_CHANNEL_COUNT (SRNOS_SERIAL_PORT_COUNT - 1u)
static inline size_t SRNOS_SerialPortIndex(SRNOS_SerialPortId port) {
    return port>SRNOS_SERIAL_NONE && port<SRNOS_SERIAL_PORT_COUNT ?
        (size_t)port-1u : SRNOS_SERIAL_CHANNEL_COUNT;
}
#define SRNOS_SERIAL_RX_DMA_SIZE 256u
#define SRNOS_SERIAL_WORKER_STACK_BYTES 2048u
#define SRNOS_SERIAL_WORKER_RESERVE_BYTES 1024u
#define SRNOS_SERIAL_CHANNEL_HEAP_RESERVE_BYTES 2560u
uint32_t SRNOS_SerialHeapBudget(size_t channel_count);
/* One SDK-owned endpoint may reserve a not-yet-selected duplex UART during
 * startup. template_config.port is NONE; all other fields are frozen here.
 * Candidate bits are physical port enum minus one. Configured local ports
 * and UART7 (fixed RS485) are excluded. Count this reservation as one channel
 * in the startup heap budget. No hardware starts until first activation. */
SRNOS_SerialStatus SRNOS_SerialReserveDeferred(const SRNOS_SerialConfig *template_config,
    const void *owner, uint8_t *available_mask);
/* Task-only, zero wait, first selection is permanent. Synchronization/queue
 * storage was allocated by SerialStart; activation never allocates. The
 * existing worker performs BoardStart. Query hardware_ready before use;
 * return OK means installation, not physical UART readiness. */
SRNOS_SerialStatus SRNOS_SerialActivateDeferred(const void *owner, SRNOS_SerialPortId port,
    SRNOS_SerialChannel **out_channel);
/* Task-only, zero wait. Request abort/drain on the shared worker. Writes are
 * rejected until cleanup completes; bytes already on the wire cannot be
 * recalled. A busy transaction lock returns TIMEOUT without changing state. */
SRNOS_SerialStatus SRNOS_SerialCancelPending(SRNOS_SerialChannel *channel);
/* Board owns DMA buffers and HAL; callbacks provide already coherent spans. */
const SRNOS_SerialConfig *SRNOS_SerialBoardConfig(SRNOS_SerialPortId);
int SRNOS_SerialBoardIsInISR(void);
int SRNOS_SerialBoardStart(const SRNOS_SerialConfig *);
int SRNOS_SerialBoardTransmit(SRNOS_SerialPortId, const uint8_t *, size_t);
int SRNOS_SerialBoardRecover(SRNOS_SerialPortId);
void SRNOS_SerialBoardAbortTx(SRNOS_SerialPortId);
void SRNOS_SerialOnRx(SRNOS_SerialPortId, const uint8_t *, size_t);
void SRNOS_SerialOnTxComplete(SRNOS_SerialPortId);
void SRNOS_SerialOnError(SRNOS_SerialPortId);
/* Cursor is normalized to [0,size); duplicate IDLE/TC positions emit nothing.
 * HT must remain enabled so a complete lap cannot be invisible. */
size_t SRNOS_SerialDmaDelta(size_t *cursor, size_t position, size_t size);

typedef struct { size_t position; bool wrap_accounted; } SRNOS_SerialDmaCursor;
size_t SRNOS_SerialDmaAdvance(SRNOS_SerialDmaCursor *,size_t position,size_t capacity,bool complete);
