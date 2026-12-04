#ifndef SRNOS_CAN_LINK_H
#define SRNOS_CAN_LINK_H

#include "SirinEmbedOS/IO/CAN/Channel.h"

#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    SRNOS_CAN_LINK_DISABLED = 0,
    SRNOS_CAN_LINK_MASTER = 1,
    SRNOS_CAN_LINK_ROUTER = 2 /* Peer identity on the wire. Local configuration accepts MASTER only. */
} SRNOS_CANLinkRole;
typedef struct {
    SRNOS_CANLinkRole role;
    uint8_t local_controller;  /* Local CAN1/2/3; CAN4 cannot be the link. */
    uint8_t router_controller; /* Expected peer CAN1/2/3. */
} SRNOS_CANLinkConfig;
typedef enum {
    SRNOS_CAN_LINK_OK = 0,
    SRNOS_CAN_LINK_INVALID = -1,
    SRNOS_CAN_LINK_CONFLICT = -2,
    SRNOS_CAN_LINK_UNAVAILABLE = -3,
    SRNOS_CAN_LINK_FROZEN = -8
} SRNOS_CANLinkResult;

typedef enum {
    SRNOS_CAN_LINK_STATE_DISABLED,
    SRNOS_CAN_LINK_STATE_DISCOVER,
    SRNOS_CAN_LINK_STATE_BEGIN,
    SRNOS_CAN_LINK_STATE_MAPPING,
    SRNOS_CAN_LINK_STATE_COMMIT,
    SRNOS_CAN_LINK_STATE_ACTIVATE,
    SRNOS_CAN_LINK_STATE_READY,
    SRNOS_CAN_LINK_STATE_FAULT
} SRNOS_CANLinkState;
typedef enum {
    SRNOS_CAN_LINK_FAILURE_NONE,
    SRNOS_CAN_LINK_FAILURE_INVALID_CONFIG,
    SRNOS_CAN_LINK_FAILURE_PEER_MISMATCH,
    SRNOS_CAN_LINK_FAILURE_MAP_INVALID,
    SRNOS_CAN_LINK_FAILURE_MAP_CHANGED,
    SRNOS_CAN_LINK_FAILURE_HANDSHAKE_TIMEOUT,
    SRNOS_CAN_LINK_FAILURE_HEARTBEAT_TIMEOUT,
    SRNOS_CAN_LINK_FAILURE_PEER_RESTART,
    SRNOS_CAN_LINK_FAILURE_PEER_FAULT,
    SRNOS_CAN_LINK_FAILURE_QUEUE_OVERFLOW,
    SRNOS_CAN_LINK_FAILURE_BACKEND_ERROR
} SRNOS_CANLinkFailure;
typedef struct {
    SRNOS_CANLinkState state;
    SRNOS_CANLinkFailure failure;
    uint64_t session;
    uint32_t map_hash, record_count;
    uint32_t tx_packets, rx_packets, tx_samples, rx_samples;
    uint32_t forwarded_frames, invalid_packets, session_rejects;
    uint32_t rx_overflow, sample_dropped, sample_gaps;
    uint32_t event_retries, event_acked;
    uint32_t tx_inflight, sample_depth, rx_depth;
    uint32_t generation, reconnect_count, reset_count, stop_frames;
    uint32_t event_timeouts, feedback_gaps, consumer_pending;
    bool business_ready, time_synchronized;
    int32_t remote_clock_offset_us; /* Router minus master, modulo 2^32 us. */
    uint32_t time_rtt_us, time_uncertainty_us;
} SRNOS_CANLinkStatus;

typedef uint8_t SRNOS_CANLinkConsumer;
typedef enum {
    SRNOS_CAN_LINK_EVENT_RESET_REQUIRED = 1,
    SRNOS_CAN_LINK_EVENT_TRANSPORT_READY,
    SRNOS_CAN_LINK_EVENT_BUSINESS_READY,
    SRNOS_CAN_LINK_EVENT_DEVICE_RESET_REQUIRED
} SRNOS_CANLinkEventKind;
typedef struct {
    uint32_t
        generation; /* DEVICE_RESET_REQUIRED uses the device generation; other kinds use Link generation. */
    SRNOS_CANLinkEventKind kind;
    SRNOS_CANLinkFailure reason;
    uint64_t session;
    uint8_t channel, entity; /* DEVICE_RESET_REQUIRED: Router physical channel and frozen entity. */
} SRNOS_CANLinkEvent;
/* Startup-only, bounded to eight independent consumers. Each task polls its
 * own subscription at its control boundary, resets PID/state/enable requests,
 * then acknowledges the generation. An unacknowledged reset cannot be skipped
 * by a later READY event. MASTER gates business on all acknowledgements.
 * No callback runs in the high-priority CAN worker. */
SRNOS_CANLinkResult SRNOS_CANLinkSubscribe(SRNOS_CANLinkConsumer *out);
bool SRNOS_CANLinkPollEvent(SRNOS_CANLinkConsumer consumer, SRNOS_CANLinkEvent *out);
bool SRNOS_CANLinkAcknowledgeReset(SRNOS_CANLinkConsumer consumer, uint32_t generation);

typedef enum {
    SRNOS_CAN_LINK_DEVICE_READY = 0,
    SRNOS_CAN_LINK_DEVICE_RESET_REQUIRED,
    SRNOS_CAN_LINK_DEVICE_WAITING
} SRNOS_CANLinkDeviceState;
typedef enum {
    SRNOS_CAN_LINK_DEVICE_REASON_NONE = 0,
    SRNOS_CAN_LINK_DEVICE_REASON_BUS,
    SRNOS_CAN_LINK_DEVICE_REASON_COMMAND_LEASE,
    SRNOS_CAN_LINK_DEVICE_REASON_EVENT
} SRNOS_CANLinkDeviceReason;
typedef struct {
    uint32_t generation, reset_count, rejected_samples, event_failures;
    uint32_t command_id;
    SRNOS_CANLinkDeviceState state;
    SRNOS_CANLinkDeviceReason reason;
    uint8_t channel, entity, group_slot;
} SRNOS_CANLinkDeviceStatus;
/* Frozen entity identity is supplied by DEVICE_RESET_REQUIRED. This copied
 * status describes output admission, never device feedback online or physical
 * execution. channel is the Router physical CAN channel; group_slot is 0..3
 * for a grouped command, otherwise SRNOS_CAN_ROUTE_RAW_SLOT (255).
 * Every MASTER consumer handles a device reset independently, clears only the
 * affected control state, and acknowledges its device generation. VT/input
 * consumers may acknowledge without invalidating their unrelated inputs.
 * Targets written before the final reopening are cleared again.
 * Device generation is scoped to the current Link session and restarts at 1
 * after a new session; it must not be compared across sessions. The three
 * diagnostic counters accumulate for this local boot. GetDeviceStatus returns
 * false while no current-session device state is ready. A global RESET replaces
 * old device events. AcknowledgeDeviceReset requires the session from the event
 * as well as its generation, after this consumer has acknowledged global RESET;
 * a delayed acknowledgement from another session cannot release a new reset.
 * It returns false when this consumer has no pending reset for that entity. */
bool SRNOS_CANLinkGetDeviceStatus(uint8_t entity, SRNOS_CANLinkDeviceStatus *out);
bool SRNOS_CANLinkAcknowledgeDeviceReset(SRNOS_CANLinkConsumer consumer, uint8_t entity, uint32_t generation,
                                         uint64_t session);

typedef enum {
    SRNOS_CAN_LINK_TRACE_MASTER_COMMAND = 1,
    SRNOS_CAN_LINK_TRACE_ROUTER_COMMAND,
    SRNOS_CAN_LINK_TRACE_ROUTER_FEEDBACK,
    SRNOS_CAN_LINK_TRACE_MASTER_FEEDBACK,
    SRNOS_CAN_LINK_TRACE_COMMAND_DELAY,
    SRNOS_CAN_LINK_TRACE_FEEDBACK_DELAY,
    SRNOS_CAN_LINK_TRACE_STOP
} SRNOS_CANLinkTraceStage;
typedef struct {
    uint32_t sequence, local_time_us, generation, can_id;
    int32_t delay_us; /* Only DELAY stages: estimate, not a hardware timestamp. */
    uint32_t uncertainty_us;
    uint16_t source_sequence;
    uint8_t stage, channel, length, record_tag;
    uint8_t data[8];
} SRNOS_CANLinkTrace;
/* Task-context independent cursor, initially zero. Copies the next retained
 * entry; lagging readers advance to the oldest retained entry. sequence gaps
 * expose overwritten observations. Times use the low 32 bits of TimeUs;
 * comparisons require a span below 2^31 us. Neither trace nor time sync is a
 * safety deadline, authentication or proof of actuator execution. */
bool SRNOS_CANLinkReadTrace(uint32_t *cursor, SRNOS_CANLinkTrace *out);

/* Declare the local MASTER once. A build without the client returns UNAVAILABLE.
 * Omitting this call keeps the link disabled. Call inside
 * ApplicationConfigure/bind_channels, before registering remote
 * devices. Copies the descriptor. An identical repeated declaration is OK;
 * changing it is rejected. Failure makes no ownership change. Both controller
 * numbers are independent. Configure SystemConfig.can[local_controller-1]
 * as FD+BRS as well; final startup validation checks that policy.
 * Existing local Classic/FD registrations or queued Classic one-shots on the
 * selected controller cause CONFLICT. The public CAN/FD APIs cannot use it
 * after reservation. No I/O, allocation or worker is started here. The SDK
 * generates the motor manifest before freeze, then negotiates it using the
 * reserved native TX worker. Recoverable faults zero cached commands, notify
 * consumers and retry the same frozen map with a new session. Incompatible
 * configuration stays closed. Old targets/events are never replayed. */
SRNOS_CANLinkResult SRNOS_CANLinkConfigure(const SRNOS_CANLinkConfig *config);
/* Frozen copy only; false before freeze or for NULL. Disabled by default. */
bool SRNOS_CANLinkGetConfig(SRNOS_CANLinkConfig *out);
/* Task-context copied status. False before SDK preparation or for NULL.
 * READY is transport readiness, not actuator acknowledgement. Event ACK means
 * admission to the Router downstream queue, not physical motor execution.
 * business_ready additionally requires all reset acknowledgements. Setters
 * retain object semantics; applications must wait for business_ready and the
 * relevant DeviceStatus READY before requesting output. Global consumer_pending
 * does not count device-reset acknowledgements. The SDK clears cached targets
 * again before reopening either gate. */
bool SRNOS_CANLinkGetStatus(SRNOS_CANLinkStatus *out);

/* Fixed input stream diagnostics, independent of actuator/link status ABI.
 * A sample is one complete 104-byte body transported in two 64-byte FD frames.
 * tx_samples means both frames admitted, rx_samples means complete delivery
 * to the service; neither means a valid/usable INS attitude. CRC is over the
 * unchanged 104-byte body. Compare token and session together. */
typedef struct {
    uint64_t session;
    uint32_t generation;
    uint32_t tx_samples, rx_samples, tx_frames, rx_frames;
    uint32_t dropped, invalid, partial_timeouts;
    uint32_t tx_crc, rx_crc;
    uint16_t tx_token, rx_token, period_ms;
    bool active;
} SRNOS_CANLinkStreamStatus;
bool SRNOS_CANLinkGetStreamStatus(SRNOS_CANLinkStreamStatus *out);
/* Complete protocol-packet diagnostics, independent of motor/INS status ABI.
 * tx_packets counts packets whose fragments were all admitted to CAN; rx_packets
 * counts complete packets admitted to the service FIFO, not UART completion or
 * application acceptance. Queues are four packets each, maximum 309 bytes.
 * dropped counts failed admitted packet attempts; invalid/duplicates/out_of_order
 * count rejected fragments. READY/session admission rejects are counted only in
 * LinkStatus.session_rejects, before these rx_frames/dropped counters. reset_dropped
 * counts local queued/partial objects cleared, not every packet lost across an
 * interruption. Zero dropped therefore is not end-to-end losslessness. No packet
 * retransmission or delivery acknowledgement is implied. All counters are
 * cumulative modulo 2^32 across link recovery. */
typedef struct {
    uint64_t session;
    uint32_t generation;
    uint32_t tx_packets, rx_packets, tx_frames, rx_frames;
    uint32_t tx_full, rx_full, dropped, expired, invalid, partial_timeouts;
    uint32_t duplicates, out_of_order, reset_dropped;
    uint16_t tx_token, rx_token;
    uint8_t tx_depth, rx_depth, kind, port;
    bool active;
} SRNOS_CANLinkPacketStatus;
bool SRNOS_CANLinkGetPacketStatus(SRNOS_CANLinkPacketStatus *out);
/* Cumulative modulo-2^32 FD frame counts by raw DLC code 0..15. TX counts
 * hardware admission, RX counts link-address frames observed in the worker,
 * including invalid/late protocol frames. Includes control, measurement,
 * Classic aggregation, input stream and protocol packets. Use bounded-window unsigned deltas;
 * these counters exclude hardware retries/error frames and are not a scope. */
typedef struct {
    uint32_t tx_dlc_frames[16], rx_dlc_frames[16];
} SRNOS_CANLinkTraffic;
bool SRNOS_CANLinkGetTraffic(SRNOS_CANLinkTraffic *out);
#ifdef __cplusplus
}
#endif
#endif
