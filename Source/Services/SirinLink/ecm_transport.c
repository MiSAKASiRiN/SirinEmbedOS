#include "ecm_transport.h"
#if SRNOS_NETWORK_EXTENDED_ENABLE
#include "SirinEmbedOS/Core/C/Endian.h"
#include "SirinEmbedOS/Diagnostics/Watch/Watch.h"
#include "SirinEmbedOS/Kernel/System.h"
#include "Services/USB/boot_diag.h"
#include <string.h>

enum {
    SRNOS_ECM_TOKEN_BYTES = 16,
    SRNOS_ECM_SAMPLE_HEADER_BYTES = 20,
    SRNOS_ECM_HANDSHAKE_MS = 3000
};
typedef struct {
    uint32_t id, since;
    uint16_t used;
    uint8_t bytes[4 + SRNOS_ECM_TOKEN_BYTES];
    bool ready;
} SRNOS_SirinLinkECMEndpoint;
static SRNOS_SirinLinkECMEndpoint control, log_endpoint;
static uint16_t udp_local, log_port, udp_peer;
static uint8_t peer[4], token[SRNOS_ECM_TOKEN_BYTES];
static unsigned entropy_bytes;
static uint32_t sequence, log_owner, log_writer;
static TaskHandle_t comm_task;
static uint32_t notify_bits;
static bool completion, tx_success;
/* HostComm owns the handshake, datagram buffers, and all bindings. Log
 * producers read the published connection pair inside a critical section. */
static SRNOS_UDPDatagram incoming;
static uint8_t packet[SRNOS_ECM_SAMPLE_HEADER_BYTES + SRNOS_PROTOCOL_FRAME_SLOT_SIZE];

void SRNOS_SirinLinkECMConfigure(const SRNOS_NetworkConfig *network)
{
    udp_local = network->sirin_link_udp_port;
    log_port = network->log_tcp_port;
}
bool SRNOS_SirinLinkECMEnabled(void)
{
    return udp_local != 0;
}

static bool SRNOS_SirinLinkECMInit(void *user)
{
    (void)user;
    return true;
}
static bool SRNOS_SirinLinkECMStart(void *user, TaskHandle_t task, uint32_t bits)
{
    (void)user;
    comm_task = task;
    notify_bits = bits;
    return true;
}
static void SRNOS_SirinLinkECMResetEndpoint(SRNOS_SirinLinkECMEndpoint *endpoint, uint32_t id)
{
    *endpoint = (SRNOS_SirinLinkECMEndpoint){.id = id, .since = SRNOS_TimeMs()};
}
static void SRNOS_SirinLinkECMRevokeLog(void)
{
    taskENTER_CRITICAL();
    log_owner = 0;
    log_writer = 0;
    taskEXIT_CRITICAL();
    if (log_endpoint.id) {
        SRNOS_TCPClose(log_endpoint.id);
    }
    SRNOS_SirinLinkECMResetEndpoint(&log_endpoint, 0);
}
static bool SRNOS_SirinLinkECMReadPreface(SRNOS_SirinLinkECMEndpoint *e, const char magic[4],
                                          uint16_t length)
{
    if ((uint32_t)(SRNOS_TimeMs() - e->since) >= SRNOS_ECM_HANDSHAKE_MS) {
        SRNOS_TCPClose(e->id);
        return false;
    }
    e->used += SRNOS_TCPRead(e->id, e->bytes + e->used, length - e->used);
    if (e->used != length) {
        return false;
    }
    if (memcmp(e->bytes, magic, 4) == 0) {
        return true;
    }
    SRNOS_TCPClose(e->id);
    return false;
}
static void SRNOS_SirinLinkECMWriteIdentity(uint8_t out[12])
{
    SRNOS_Memory_MutableByteSpan span = SRNOS_Memory_MutableBytes(out, 12);
    SRNOS_Endian_StoreLE64(span, 0, SRNOS_SystemBootId());
    SRNOS_Endian_StoreLE32(span, 8, control.id);
}
static void SRNOS_SirinLinkECMHandshake(void)
{
    if (!SRNOS_SirinLinkECMReadPreface(&control, "SLK1", 4)) {
        return;
    }
    while (entropy_bytes < SRNOS_ECM_TOKEN_BYTES) {
        uint32_t word;
        if (!SRNOS_SystemRandomWord(&word)) {
            return;
        }
        memcpy(token + entropy_bytes, &word, sizeof(word));
        entropy_bytes += sizeof(word);
    }
    uint8_t welcome[36] = {'S', 'L', 'K', '1'};
    memcpy(welcome + 4, token, SRNOS_ECM_TOKEN_BYTES);
    SRNOS_SirinLinkECMWriteIdentity(welcome + 20);
    SRNOS_Memory_MutableByteSpan span = SRNOS_Memory_MutableBytes(welcome, sizeof(welcome));
    SRNOS_Endian_StoreLE16(span, 32, udp_local);
    SRNOS_Endian_StoreLE16(span, 34, log_port);
    control.ready = SRNOS_TCPWrite(control.id, welcome, sizeof(welcome)) == sizeof(welcome);
}
static void SRNOS_SirinLinkECMBindUDP(void)
{
    if (SRNOS_UDPReceive(udp_local, &incoming) != SRNOS_NETWORK_OK ||
        incoming.length != 4 + SRNOS_ECM_TOKEN_BYTES || memcmp(incoming.source_address, peer, 4) ||
        memcmp(incoming.data, "SUB1", 4) ||
        memcmp(incoming.data + 4, token, SRNOS_ECM_TOKEN_BYTES) ||
        (udp_peer && udp_peer != incoming.source_port)) {
        return;
    }
    uint8_t ack[16] = {'S', 'U', 'A', '1'};
    SRNOS_SirinLinkECMWriteIdentity(ack + 4);
    if (SRNOS_UDPSend(udp_local, peer, incoming.source_port, ack, sizeof(ack)) ==
        SRNOS_NETWORK_OK) {
        udp_peer = incoming.source_port;
    }
}
static void SRNOS_SirinLinkECMBindLog(const SRNOS_TCPStatus *s)
{
    if (s->connection != log_endpoint.id) {
        SRNOS_SirinLinkECMRevokeLog();
        SRNOS_SirinLinkECMResetEndpoint(&log_endpoint, s->connection);
    }
    if (!s->connection || log_endpoint.ready) {
        return;
    }
    if (!control.ready || memcmp(s->peer_address, peer, 4)) {
        SRNOS_TCPClose(s->connection);
        return;
    }
    if (!SRNOS_SirinLinkECMReadPreface(&log_endpoint, "SLG1", 4 + SRNOS_ECM_TOKEN_BYTES)) {
        return;
    }
    if (memcmp(log_endpoint.bytes + 4, token, SRNOS_ECM_TOKEN_BYTES)) {
        SRNOS_TCPClose(s->connection);
        return;
    }
    /* The fresh log ring has 4096 bytes. Replay at most the 2048-byte boot
     * snapshot before publishing this writer to any live log producer. */
    SRNOS_BootDiagReplayReset();
    const uint8_t *data;
    size_t length;
    while (SRNOS_BootDiagReplayPeek(&data, &length)) {
        if (SRNOS_TCPWrite(s->connection, data, length) != length ||
            !SRNOS_BootDiagReplayCommit(length)) {
            SRNOS_TCPClose(s->connection);
            return;
        }
    }
    taskENTER_CRITICAL();
    log_owner = control.id;
    log_writer = s->connection;
    taskEXIT_CRITICAL();
    log_endpoint.ready = true;
}
static bool SRNOS_SirinLinkECMPollConnection(void *user)
{
    (void)user;
    SRNOS_TCPStatus s;
    if (!SRNOS_TCPGetStatus(0, &s)) {
        return false;
    }
    if (s.connection != control.id) {
        SRNOS_SirinLinkECMRevokeLog();
        SRNOS_SirinLinkECMResetEndpoint(&control, s.connection);
        memcpy(peer, s.peer_address, sizeof(peer));
        udp_peer = 0;
        sequence = 0;
        entropy_bytes = 0;
        memset(token, 0, sizeof(token));
    }
    if (control.id && !control.ready) {
        SRNOS_SirinLinkECMHandshake();
    }
    if (control.ready) {
        SRNOS_SirinLinkECMBindUDP();
    }
    if (log_port && SRNOS_TCPGetStatus(1, &s)) {
        SRNOS_SirinLinkECMBindLog(&s);
    }
    return control.ready;
}
static uint32_t SRNOS_SirinLinkECMGeneration(void *user)
{
    (void)user;
    return control.ready ? control.id : 0;
}
static bool SRNOS_SirinLinkECMSamplesReady(void *user)
{
    (void)user;
    return udp_peer != 0;
}
static uint32_t SRNOS_SirinLinkECMOverflow(void *user)
{
    (void)user;
    return 0;
}
static size_t SRNOS_SirinLinkECMReadStream(void *user, uint8_t *out, size_t capacity)
{
    (void)user;
    return control.ready ? SRNOS_TCPRead(control.id, out, capacity) : 0;
}
static SRNOS_SirinLinkCoreTxResult SRNOS_SirinLinkECMSubmit(void *user, bool sample,
                                                            const uint8_t *data, size_t n)
{
    (void)user;
    if (!control.ready) {
        return SRNOS_SIRIN_LINK_TX_DISCONNECTED;
    }
    if (n > SRNOS_PROTOCOL_FRAME_SLOT_SIZE) {
        return SRNOS_SIRIN_LINK_TX_ERROR;
    }
    if (!sample) {
        if (!SRNOS_TCPWrite(control.id, data, n)) {
            return SRNOS_SIRIN_LINK_TX_BUSY;
        }
        tx_success = true;
    } else {
        tx_success = false;
        if (udp_peer) {
            memcpy(packet, "SUT1", 4);
            SRNOS_SirinLinkECMWriteIdentity(packet + 4);
            SRNOS_Endian_StoreLE32(SRNOS_Memory_MutableBytes(packet, SRNOS_ECM_SAMPLE_HEADER_BYTES),
                                   16, sequence++);
            memcpy(packet + SRNOS_ECM_SAMPLE_HEADER_BYTES, data, n);
            tx_success = SRNOS_UDPSend(udp_local, peer, udp_peer, packet,
                                       SRNOS_ECM_SAMPLE_HEADER_BYTES + n) == SRNOS_NETWORK_OK;
        }
    }
    /* Both APIs have copied the frame (or reported a local drop). Never wait
     * for UDP delivery or let its backpressure stall command responses. */
    completion = true;
    xTaskNotify(comm_task, notify_bits, eSetBits);
    return SRNOS_SIRIN_LINK_TX_ACCEPTED;
}
static bool SRNOS_SirinLinkECMTakeComplete(void *user, bool *success)
{
    (void)user;
    if (!completion) {
        return false;
    }
    completion = false;
    *success = tx_success;
    return true;
}
const SRNOS_SirinLinkTransport *SRNOS_SirinLinkECMTransport(void)
{
    static const SRNOS_SirinLinkTransport transport = {
        .init = SRNOS_SirinLinkECMInit,
        .start_rx = SRNOS_SirinLinkECMStart,
        .rx_read = SRNOS_SirinLinkECMReadStream,
        .rx_overflow_bytes = SRNOS_SirinLinkECMOverflow,
        .tx_submit = SRNOS_SirinLinkECMSubmit,
        .tx_take_complete = SRNOS_SirinLinkECMTakeComplete,
        .is_connected = SRNOS_SirinLinkECMPollConnection,
        .session_generation = SRNOS_SirinLinkECMGeneration,
        .samples_ready = SRNOS_SirinLinkECMSamplesReady,
    };
    return &transport;
}
bool SRNOS_SirinLinkECMLogSubmit(void *user, const uint8_t *data, size_t n)
{
    (void)user;
    if (!data || !n || n > UINT16_MAX) {
        return false;
    }
    SRNOS_TCPStatus owner;
    taskENTER_CRITICAL();
    bool sent = log_writer && SRNOS_TCPGetStatus(0, &owner) && owner.connection == log_owner &&
                SRNOS_TCPWrite(log_writer, data, n) == n;
    if (sent) {
        SRNOS_DebugLog.usb_tx_bytes += (uint32_t)n;
    } else {
        SRNOS_DebugLog.usb_tx_drop += (uint32_t)n;
    }
    taskEXIT_CRITICAL();
    return sent;
}
#endif
