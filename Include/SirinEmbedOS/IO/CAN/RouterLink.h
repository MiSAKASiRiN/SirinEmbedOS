#ifndef SRNOS_CAN_ROUTER_LINK_H
#define SRNOS_CAN_ROUTER_LINK_H

#include "SirinEmbedOS/IO/CAN/Channel.h"

#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    SRNOS_CAN_ROUTER_LINK_DISABLED = 0,
    SRNOS_CAN_ROUTER_LINK_MASTER = 1,
    SRNOS_CAN_ROUTER_LINK_ROUTER = 2
} SRNOS_CANRouterLinkRole;
typedef struct {
    SRNOS_CANRouterLinkRole role;
    uint8_t local_controller; /* Local CAN1/2/3; CAN4 cannot be the link. */
    uint8_t router_controller; /* MASTER: expected Router link CAN1/2/3.
                               * ROUTER: zero; its local_controller is authoritative. */
} SRNOS_CANRouterLinkConfig;
typedef enum {
    SRNOS_CAN_ROUTER_LINK_OK = 0,
    SRNOS_CAN_ROUTER_LINK_INVALID = -1,
    SRNOS_CAN_ROUTER_LINK_CONFLICT = -2,
    SRNOS_CAN_ROUTER_LINK_UNAVAILABLE = -3,
    SRNOS_CAN_ROUTER_LINK_FROZEN = -8
} SRNOS_CANRouterLinkResult;

typedef enum {
    SRNOS_CAN_ROUTER_LINK_STATE_DISABLED, SRNOS_CAN_ROUTER_LINK_STATE_DISCOVER,
    SRNOS_CAN_ROUTER_LINK_STATE_BEGIN, SRNOS_CAN_ROUTER_LINK_STATE_MAPPING,
    SRNOS_CAN_ROUTER_LINK_STATE_COMMIT, SRNOS_CAN_ROUTER_LINK_STATE_ACTIVATE,
    SRNOS_CAN_ROUTER_LINK_STATE_READY, SRNOS_CAN_ROUTER_LINK_STATE_FAULT
} SRNOS_CANRouterLinkState;
typedef enum {
    SRNOS_CAN_ROUTER_LINK_FAILURE_NONE, SRNOS_CAN_ROUTER_LINK_FAILURE_INVALID_CONFIG,
    SRNOS_CAN_ROUTER_LINK_FAILURE_PEER_MISMATCH, SRNOS_CAN_ROUTER_LINK_FAILURE_MAP_INVALID,
    SRNOS_CAN_ROUTER_LINK_FAILURE_MAP_CHANGED, SRNOS_CAN_ROUTER_LINK_FAILURE_HANDSHAKE_TIMEOUT,
    SRNOS_CAN_ROUTER_LINK_FAILURE_HEARTBEAT_TIMEOUT, SRNOS_CAN_ROUTER_LINK_FAILURE_PEER_RESTART,
    SRNOS_CAN_ROUTER_LINK_FAILURE_PEER_FAULT, SRNOS_CAN_ROUTER_LINK_FAILURE_QUEUE_OVERFLOW,
    SRNOS_CAN_ROUTER_LINK_FAILURE_BACKEND_ERROR
} SRNOS_CANRouterLinkFailure;
typedef struct {
    SRNOS_CANRouterLinkState state;
    SRNOS_CANRouterLinkFailure failure;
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
} SRNOS_CANRouterLinkStatus;

typedef uint8_t SRNOS_CANRouterLinkConsumer;
typedef enum {
    SRNOS_CAN_ROUTER_LINK_EVENT_RESET_REQUIRED = 1,
    SRNOS_CAN_ROUTER_LINK_EVENT_TRANSPORT_READY,
    SRNOS_CAN_ROUTER_LINK_EVENT_BUSINESS_READY,
    SRNOS_CAN_ROUTER_LINK_EVENT_DEVICE_RESET_REQUIRED
} SRNOS_CANRouterLinkEventKind;
typedef struct {
    uint32_t generation; /* DEVICE_RESET_REQUIRED uses the device generation; other kinds use RouterLink generation. */
    SRNOS_CANRouterLinkEventKind kind;
    SRNOS_CANRouterLinkFailure reason;
    uint64_t session;
    uint8_t channel, entity; /* DEVICE_RESET_REQUIRED: Router physical channel and frozen entity. */
} SRNOS_CANRouterLinkEvent;
/* Startup-only, bounded to eight independent consumers. Each task polls its
 * own subscription at its control boundary, resets PID/state/enable requests,
 * then acknowledges the generation. An unacknowledged reset cannot be skipped
 * by a later READY event. MASTER gates business on all acknowledgements;
 * ROUTER subscribers observe/reset local state without delaying STOP/relay.
 * No callback runs in the high-priority CAN worker. */
SRNOS_CANRouterLinkResult SRNOS_CANRouterLinkSubscribe(SRNOS_CANRouterLinkConsumer *out);
bool SRNOS_CANRouterLinkPollEvent(SRNOS_CANRouterLinkConsumer consumer, SRNOS_CANRouterLinkEvent *out);
bool SRNOS_CANRouterLinkAcknowledgeReset(SRNOS_CANRouterLinkConsumer consumer, uint32_t generation);

typedef enum {
    SRNOS_CAN_ROUTER_LINK_DEVICE_READY = 0,
    SRNOS_CAN_ROUTER_LINK_DEVICE_RESET_REQUIRED,
    SRNOS_CAN_ROUTER_LINK_DEVICE_WAITING
} SRNOS_CANRouterLinkDeviceState;
typedef enum {
    SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_NONE = 0,
    SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_BUS,
    SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_COMMAND_LEASE,
    SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT
} SRNOS_CANRouterLinkDeviceReason;
typedef struct {
    uint32_t generation, reset_count, rejected_samples, event_failures;
    uint32_t command_id;
    SRNOS_CANRouterLinkDeviceState state;
    SRNOS_CANRouterLinkDeviceReason reason;
    uint8_t channel, entity, group_slot;
} SRNOS_CANRouterLinkDeviceStatus;
/* Frozen entity identity is supplied by DEVICE_RESET_REQUIRED. This copied
 * status describes output admission, never device feedback online or physical
 * execution. channel is the Router physical CAN channel; group_slot is 0..3
 * for a grouped command, otherwise SRNOS_CAN_ROUTE_RAW_SLOT (255).
 * Every MASTER consumer handles a device reset independently, clears only the
 * affected control state, and acknowledges its device generation. VT/input
 * consumers may acknowledge without invalidating their unrelated inputs.
 * Targets written before the final reopening are cleared again.
 * Device generation is scoped to the current RouterLink session and restarts at 1
 * after a new session; it must not be compared across sessions. The three
 * diagnostic counters accumulate for this local boot. GetDeviceStatus returns
 * false while no current-session device state is ready. A global RESET replaces
 * old device events. AcknowledgeDeviceReset requires the session from the event
 * as well as its generation, after this consumer has acknowledged global RESET;
 * a delayed acknowledgement from another session cannot release a new reset.
 * It returns false when this consumer has no pending reset for that entity. */
bool SRNOS_CANRouterLinkGetDeviceStatus(uint8_t entity, SRNOS_CANRouterLinkDeviceStatus *out);
bool SRNOS_CANRouterLinkAcknowledgeDeviceReset(SRNOS_CANRouterLinkConsumer consumer,
                                      uint8_t entity, uint32_t generation, uint64_t session);

typedef enum {
    SRNOS_CAN_ROUTER_LINK_TRACE_MASTER_COMMAND = 1,
    SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND,
    SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_FEEDBACK,
    SRNOS_CAN_ROUTER_LINK_TRACE_MASTER_FEEDBACK,
    SRNOS_CAN_ROUTER_LINK_TRACE_COMMAND_DELAY,
    SRNOS_CAN_ROUTER_LINK_TRACE_FEEDBACK_DELAY,
    SRNOS_CAN_ROUTER_LINK_TRACE_STOP
} SRNOS_CANRouterLinkTraceStage;
typedef struct {
    uint32_t sequence, local_time_us, generation, can_id;
    int32_t delay_us; /* Only DELAY stages: estimate, not a hardware timestamp. */
    uint32_t uncertainty_us;
    uint16_t source_sequence;
    uint8_t stage, channel, length, record_tag;
    uint8_t data[8];
} SRNOS_CANRouterLinkTrace;
/* Task-context independent cursor, initially zero. Copies the next retained
 * entry; lagging readers advance to the oldest retained entry. sequence gaps
 * expose overwritten observations. Times use the low 32 bits of TimeUs;
 * comparisons require a span below 2^31 us. Neither trace nor time sync is a
 * safety deadline, authentication or proof of actuator execution. */
bool SRNOS_CANRouterLinkReadTrace(uint32_t *cursor, SRNOS_CANRouterLinkTrace *out);

/* Declare MASTER or ROUTER once; omit this call for DISABLED. Call inside
 * ApplicationConfigure/bind_channels, before registering remote
 * devices. OFF or a role different from the build returns UNAVAILABLE.
 * Copies the descriptor. An identical repeated declaration is OK;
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
SRNOS_CANRouterLinkResult SRNOS_CANRouterLinkConfigure(const SRNOS_CANRouterLinkConfig *config);
/* Frozen copy only; false before freeze or for NULL. Disabled by default. */
bool SRNOS_CANRouterLinkGetConfig(SRNOS_CANRouterLinkConfig *out);
/* Task-context copied status. False before SDK preparation or for NULL.
 * READY is transport readiness, not actuator acknowledgement. Event ACK means
 * admission to the Router downstream queue, not physical motor execution.
 * business_ready additionally requires all reset acknowledgements. Setters
 * retain object semantics; applications must wait for business_ready and the
 * relevant DeviceStatus READY before requesting output. Global consumer_pending
 * does not count device-reset acknowledgements. The SDK clears cached targets
 * again before reopening either gate. */
bool SRNOS_CANRouterLinkGetStatus(SRNOS_CANRouterLinkStatus *out);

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
} SRNOS_CANRouterLinkStreamStatus;
bool SRNOS_CANRouterLinkGetStreamStatus(SRNOS_CANRouterLinkStreamStatus *out);
/* Complete protocol-packet diagnostics, independent of motor/INS status ABI.
 * tx_packets counts packets whose fragments were all admitted to CAN; rx_packets
 * counts complete packets admitted to the service FIFO, not UART completion or
 * application acceptance. Queues are four packets each, maximum 309 bytes.
 * dropped counts failed admitted packet attempts; invalid/duplicates/out_of_order
 * count rejected fragments. READY/session admission rejects are counted only in
 * RouterLinkStatus.session_rejects, before these rx_frames/dropped counters. reset_dropped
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
} SRNOS_CANRouterLinkPacketStatus;
bool SRNOS_CANRouterLinkGetPacketStatus(SRNOS_CANRouterLinkPacketStatus *out);
/* Cumulative modulo-2^32 FD frame counts by raw DLC code 0..15. TX counts
 * hardware admission, RX counts link-address frames observed in the worker,
 * including invalid/late protocol frames. Includes control, measurement,
 * Classic aggregation, input stream and protocol packets. Use bounded-window unsigned deltas;
 * these counters exclude hardware retries/error frames and are not a scope. */
typedef struct {
    uint32_t tx_dlc_frames[16], rx_dlc_frames[16];
} SRNOS_CANRouterLinkTraffic;
bool SRNOS_CANRouterLinkGetTraffic(SRNOS_CANRouterLinkTraffic *out);
#ifdef __cplusplus
}
#endif
#endif
