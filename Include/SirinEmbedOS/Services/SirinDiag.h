#ifndef SRNOS_SIRINDIAG_H
#define SRNOS_SIRINDIAG_H
#include "SirinEmbedOS/Services/SirinLink/SirinLink.h"
#include "SirinEmbedOS/Services/Telemetry.h"
#ifdef __cplusplus
extern "C" {
#endif
#define SRNOS_DIAG_OBJECT_LIMIT 65u
#define SRNOS_DIAG_JSON_BYTES 2048u
typedef enum {
    SRNOS_DIAG_DEVICE = 0,
    SRNOS_DIAG_SOURCE = 1,
    SRNOS_DIAG_SIGNAL = 2
} SRNOS_DiagObjectKind;
typedef struct {
    SRNOS_DiagObjectKind kind;
    uint32_t id;
    SRNOS_TelemetryHandle signal; /* Registered handle for SIGNAL, ignored otherwise. */
    const char *json;             /* Immutable UTF-8, length in bytes, no trailing NUL. */
    uint16_t length;
} SRNOS_DiagObject;
typedef struct {
    uint64_t last_rx_us, last_valid_us; /* UINT64_MAX when unknown. */
    uint8_t health, rx_activity, decoder_state, selected_mode;
    uint32_t flags;
    uint16_t last_error;
    uint32_t queue_depth_bytes, stream_generation, counter_valid_mask;
    /* RX, filtered, capture drops, queue drops, budget drops, TX drops,
     * decode errors, emitted datagrams, coalesced status. */
    uint64_t counters[9];
} SRNOS_DiagStatus;
typedef struct {
    uint32_t revision;
    const SRNOS_DiagObject *objects; /* Sorted by (kind, id). Device ID is zero. */
    size_t count;
    void (*status)(uint32_t source_id, SRNOS_DiagStatus *out); /* Optional. */
} SRNOS_DiagConfig;
/* Call during sirin_link_setup, after registering referenced telemetry handles.
 * The catalog, JSON and callbacks must outlive the firmware. Status callbacks
 * run in HostComm and must read bounded snapshots without blocking. */
SRNOS_SirinLinkResult SRNOS_DiagRegister(SRNOS_SirinLinkRegistration *registration,
                                         const SRNOS_DiagConfig *config);
#ifdef __cplusplus
}
#endif
#endif
