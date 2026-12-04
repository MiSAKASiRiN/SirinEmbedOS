#include "cdc_transport.h"
#include "Services/Logging/debug_port_internal.h"

static bool SRNOS_SirinLinkCDCInit(void *user)
{
    (void)user;
    SRNOS_DebugPortInit();
    return true;
}
static bool SRNOS_SirinLinkCDCStart(void *user, TaskHandle_t task, uint32_t bits)
{
    (void)user;
    SRNOS_DebugPortRegisterTxServiceTask(task);
    return SRNOS_DebugPortStartRx(task, bits) == SRNOS_DEBUG_PORT_RX_OK;
}
static size_t SRNOS_SirinLinkCDCRead(void *user, uint8_t *data, size_t size)
{
    (void)user;
    return SRNOS_DebugPortRead(data, size);
}
static uint32_t SRNOS_SirinLinkCDCOverflow(void *user)
{
    (void)user;
    return SRNOS_DebugPortGetRxOverflowBytes();
}
static uint32_t SRNOS_SirinLinkCDCGeneration(void *user)
{
    (void)user;
    return SRNOS_DebugPortGetSessionGeneration();
}
static bool SRNOS_SirinLinkCDCConnected(void *user)
{
    (void)user;
    return SRNOS_DebugPortIsConfigured();
}
static bool SRNOS_SirinLinkCDCTakeComplete(void *user, bool *success)
{
    (void)user;
    return SRNOS_DebugPortTakeTxComplete(success);
}
static SRNOS_SirinLinkCoreTxResult SRNOS_SirinLinkCDCSubmit(void *user, bool sample,
                                                            const uint8_t *data, size_t size)
{
    (void)user;
    (void)sample;
    switch (SRNOS_DebugPortTryTransmit(data, size)) {
    case SRNOS_DEBUG_PORT_WRITE_OK:
        return SRNOS_SIRIN_LINK_TX_ACCEPTED;
    case SRNOS_DEBUG_PORT_WRITE_FULL:
        return SRNOS_SIRIN_LINK_TX_BUSY;
    case SRNOS_DEBUG_PORT_WRITE_NOT_CONFIGURED:
        return SRNOS_SIRIN_LINK_TX_DISCONNECTED;
    default:
        return SRNOS_SIRIN_LINK_TX_ERROR;
    }
}
const SRNOS_SirinLinkTransport *SRNOS_SirinLinkCDCTransport(void)
{
    static const SRNOS_SirinLinkTransport transport = {
        .init = SRNOS_SirinLinkCDCInit,
        .start_rx = SRNOS_SirinLinkCDCStart,
        .rx_read = SRNOS_SirinLinkCDCRead,
        .rx_overflow_bytes = SRNOS_SirinLinkCDCOverflow,
        .tx_submit = SRNOS_SirinLinkCDCSubmit,
        .tx_take_complete = SRNOS_SirinLinkCDCTakeComplete,
        .is_connected = SRNOS_SirinLinkCDCConnected,
        .session_generation = SRNOS_SirinLinkCDCGeneration,
    };
    return &transport;
}
