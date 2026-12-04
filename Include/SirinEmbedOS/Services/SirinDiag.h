#ifndef SRNOS_SIRINDIAG_H
#define SRNOS_SIRINDIAG_H

#include "SirinEmbedOS/Services/Telemetry.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Profile 1 numeric diagnostics. Applications publish their actual capacities
 * in their DeviceDescriptor. All limits refer to this protocol instance. */
#define SRNOS_DIAG_SIGNAL_LIMIT 32u
#define SRNOS_DIAG_SOURCE_LIMIT 32u
#define SRNOS_DIAG_ACTIVE_LIMIT 8u
#define SRNOS_DIAG_RATE_LIMIT_HZ 400u
#define SRNOS_DIAG_WATCH_LIMIT 3u
#define SRNOS_DIAG_JSON_BYTES 2048u

typedef struct {
    uint32_t object_id;
    const char *name, *unit;
    SRNOS_TelemetryType type;
    uint16_t max_hz;
    uint32_t stale_us;
} SRNOS_DiagSignal;

typedef struct {
    uint32_t value_bits, sequence;
    uint64_t sample_time_us;
    bool valid;
} SRNOS_DiagSample;

/* SourceStatus fields supplied by a project. Times are in the SDK monotonic
 * clock domain. Missing timestamps default to UINT64_MAX. Counter order is
 * rx, filtered, capture-drop, queue-drop, budget-drop, tx-drop, decode errors,
 * emitted datagrams and coalesced status. Set the bit for each valid counter. */
typedef struct {
    uint64_t last_rx_us, last_valid_us;
    uint8_t health, rx_activity, decoder_state, selected_mode;
    uint32_t flags;
    uint16_t last_error;
    uint32_t queue_depth_bytes, stream_generation, counter_valid_mask;
    uint64_t counters[9];
} SRNOS_DiagStatus;

typedef struct {
    uint32_t descriptor_revision, catalog_hash;
    uint16_t udp_port; /* A registered local listener. */
    const uint32_t *source_ids;
    size_t source_count;
    const SRNOS_DiagSignal *signals; /* SOURCE index equals array index. */
    size_t signal_count;
    /* Return UTF-8 JSON byte count, or zero on failure. Content must be
     * stable for the revision. Only listed objects can be read. */
    size_t (*describe)(uint8_t kind, uint32_t id, char *out, size_t capacity);
    bool (*sample)(size_t index, SRNOS_DiagSample *out);
    /* Called for project source IDs only. The SDK builds transport status
     * (source 0), timestamps, sequence numbers and the wire record. */
    void (*status)(uint32_t source_id, SRNOS_DiagStatus *out);
} SRNOS_DiagConfig;

/* Call once at startup. Config, sorted nonzero IDs, arrays and strings must
 * remain immutable for the firmware lifetime. Step from one regular task
 * (typically every 5 ms). No thread or heap allocation is performed here. */
bool SRNOS_DiagInitialize(const SRNOS_DiagConfig *config);
void SRNOS_DiagStep(void);

#ifdef __cplusplus
}
#endif
#endif
