#include "link_internal.h"
#include "link_protocol.hpp"
#include "link_stream_internal.h"
#include "link_packet_internal.h"
#include "../can_channel_internal.h"
#include "../can_controller_internal.h"
#include "../Router/can_router_core_internal.h"
#include "../Router/native_can_backend_internal.h"
#include "../Native/fdcan_internal.h"
#include "SirinEmbedOS/Kernel/System.h"
#include "SirinEmbedOS/Kernel/Thread.h"
#include "SirinEmbedOS/Config.h"
#include "SirinEmbedOS/Core/C/Endian.h"
#include "SirinEmbedOS/Core/C/CRC32.h"
#include <cstring>

#if SRNOS_CAN_ROUTER_CLIENT_ENABLE
namespace SRNOS::CAN::Link::Detail {
/* All protocol state belongs to the reserved native TX worker. Other workers
 * only copy bounded records under the same interrupt mask. No extra task/heap. */
class Guard {
    uint32_t saved_;

  public:
    Guard() : saved_(__get_BASEPRI()) {
        __set_BASEPRI_MAX(configMAX_SYSCALL_INTERRUPT_PRIORITY);
        __DSB();
        __ISB();
    }
    ~Guard() {
        __DMB();
        __set_BASEPRI(saved_);
    }
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
};
constexpr unsigned RxCapacity = 16, SampleCapacity = 64, EventCapacity = 8;
constexpr uint32_t SampleTtlMs = 20, EventRetryMs = 5, EventDeadlineMs = 100;
struct Sample {
    uint32_t time, time_us, device_generation;
    uint16_t sequence;
    uint8_t record, data[8];
};
struct Received {
    Frame frame;
    uint32_t time, time_us;
};
template <class T, unsigned N> struct Ring {
    T values[N]{};
    unsigned head{}, count{};
    bool push(const T &v) {
        if (count == N)
            return false;
        values[(head + count) % N] = v;
        ++count;
        return true;
    }
    T &front() {
        return values[head];
    }
    void pop() {
        head = (head + 1) % N;
        --count;
    }
    void clear() {
        head = count = 0;
    }
};
static Engine engine;
static SRNOS_CANLinkConfig config;
static SRNOS_CANLinkStatus status;
static SRNOS_CANLinkStreamBinding stream_binding;
static SRNOS_CANLinkStreamStatus stream_status;
static SRNOS_CANLinkTraffic traffic;
static SRNOS_CANLinkPacketBinding packet_binding;
static SRNOS_CANLinkPacketStatus packet_status;
/* Each queue slot is 320 B on ARM. The active TX packet remains in its FIFO
 * until the last fragment is admitted; no second 309-byte TX copy is needed. */
struct Packet {
    uint32_t time;
    uint16_t length, sequence;
    uint8_t data[SRNOS_CAN_LINK_PACKET_MAX_BYTES];
};
static_assert(sizeof(Packet) == 320, "Packet storage budget changed");
static_assert(sizeof(SRNOS_CANLinkPacketStatus) == 80, "Keep packet diagnostics bounded");
static Ring<Packet, SRNOS_CAN_LINK_PACKET_QUEUE_DEPTH> packet_tx, packet_rx;
static Packet packet_assembly;
static bool packet_bound, packet_rx_pending, packet_rx_seen;
static uint8_t packet_record, packet_tx_part, packet_rx_parts;
static uint16_t packet_tx_sequence, packet_rx_last;
static uint32_t packet_rx_started, packet_send_after;
constexpr size_t PacketFragmentBytes = 47, PacketFragmentHeaderBytes = 5;
constexpr uint32_t PacketAssemblyMs = 20;
static bool stream_bound, stream_rx_pending, stream_rx_seen;
static uint8_t stream_rx_payload[SRNOS_CAN_LINK_STREAM_BYTES];
static uint8_t stream_rx_parts;
static uint16_t stream_rx_sequence, stream_rx_last;
static uint32_t stream_rx_started;
constexpr uint32_t StreamDeadlineMs = 5;
static Ring<Received, RxCapacity> received;
static Ring<Sample, SampleCapacity> samples;
static Ring<Sample, EventCapacity> events;
static uint16_t source_seq[MaxRecords], sink_seq[MaxRecords];
static bool sink_seen[MaxRecords];
static bool prepared, ready, fault_cleaned, transport_announced;
static uint32_t reconnect_at, attempt_counter;
struct Consumer {
    uint32_t acknowledged, seen;
    uint64_t device_pending;
};
static Consumer consumers[8];
static uint8_t consumer_count;
static uint32_t event_serial;
static SRNOS_CANLinkEvent latest_event;
static SRNOS_CANLinkFailure reset_reason;
static SRNOS_CANLinkTrace traces[64];
static uint32_t trace_sequence;
static bool time_waiting;
static uint16_t time_sequence;
static uint32_t time_next, time_sent, time_valid_at;
static uint8_t remote_mask;
static uint32_t inflight;
static uint32_t recovery_completed;
static uint16_t data_sequence, event_sequence, last_data_sequence;
static bool data_seen, event_active;
static uint32_t event_started, event_next;
static Sample active_event;
struct Device {
    SRNOS_CANLinkDeviceStatus status;
    bool declared, blocked, request, ack_ready;
    uint32_t notify_at;
};
static Device devices[MaxRecords];
static uint64_t device_session;
static uint8_t source_adapter[MaxRecords];
static unsigned device_notice_cursor;

static uint16_t get16(const uint8_t *p) {
    uint16_t v{};
    (void)SRNOS_Endian_LoadLE16(SRNOS_Memory_Bytes(p, 2), 0, &v);
    return v;
}
static void put16(uint8_t *p, uint16_t v) {
    (void)SRNOS_Endian_StoreLE16(SRNOS_Memory_MutableBytes(p, 2), 0, v);
}
static uint32_t get32(const uint8_t *p) {
    uint32_t v{};
    (void)SRNOS_Endian_LoadLE32(SRNOS_Memory_Bytes(p, 4), 0, &v);
    return v;
}
static void put32(uint8_t *p, uint32_t v) {
    (void)SRNOS_Endian_StoreLE32(SRNOS_Memory_MutableBytes(p, 4), 0, v);
}
static uint32_t micros() {
    return uint32_t(SRNOS_TimeUs());
}
static bool newer(uint16_t a, uint16_t b) {
    return int16_t(a - b) > 0;
}
static bool elapsed(uint32_t now, uint32_t deadline) {
    return int32_t(now - deadline) >= 0;
}
static uint32_t refresh(uint32_t now) {
    const uint32_t current = SRNOS_TimeMs();
    return int32_t(current - now) > 0 ? current : now;
}
static uint32_t age_ms(uint32_t now, uint32_t then) {
    return int32_t(now - then) > 0 ? now - then : 0;
}
static bool can_record(const Record &r) {
    return r.kind == RecordKind::Business || r.kind == RecordKind::Stop;
}
static void wake() {
    SRNOS_NativeCANBackendSignalTx(config.local_controller);
}
static void initialize_devices();
static bool device_open(uint8_t entity);
static void isolate_device(uint8_t entity, SRNOS_CANLinkDeviceReason reason, uint32_t now);
static bool device_message(const Received &rx, uint32_t now);
static bool transmit_device(uint32_t now);
static bool tail_zero(const Frame &f, size_t end);
static unsigned dlc_index(uint8_t length) {
    constexpr uint8_t lengths[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    for (unsigned i = 0; i < 16; ++i)
        if (lengths[i] == length)
            return i;
    return 16;
}
static uint32_t stream_crc(const uint8_t *bytes) {
    return SRNOS_CRC32Update(SRNOS_CRC32_INIT, bytes, SRNOS_CAN_LINK_STREAM_BYTES) ^ SRNOS_CRC32_FINAL_XOR;
}
static void reset_stream() {
    stream_rx_pending = stream_rx_seen = false;
    stream_rx_parts = 0;
    stream_rx_sequence = stream_rx_last = 0;
    stream_status.active = false;
    if (stream_bound && stream_binding.reset)
        stream_binding.reset(status.generation);
}
static bool packet_ready() {
    return prepared && packet_bound && packet_record && ready && engine.Ready() &&
           packet_status.session == engine.Session() && packet_status.generation == status.generation;
}
static void reset_packet() {
    Guard g;
    const uint32_t count = packet_tx.count + packet_rx.count + (packet_rx_pending ? 1u : 0u);
    packet_status.reset_dropped += count;
    packet_status.dropped += count;
    packet_tx.clear();
    packet_rx.clear();
    packet_rx_pending = packet_rx_seen = false;
    packet_tx_part = packet_rx_parts = 0;
    packet_tx_sequence = packet_rx_last = 0;
    packet_status.tx_depth = packet_status.rx_depth = 0;
    packet_status.active = false;
    packet_send_after = SRNOS_TimeMs();
}
static void retire_packet_rx() {
    packet_rx_last = packet_assembly.sequence;
    packet_rx_seen = true;
    packet_rx_pending = false;
    packet_rx_parts = 0;
}
/* All packet mutation is bounded by one interrupt guard. Neither this path
 * nor reassembly invokes service/application callbacks in the CAN worker. */
static void expire_packet(uint32_t now) {
    Guard g;
    while (packet_tx.count && age_ms(now, packet_tx.front().time) >= SRNOS_CAN_LINK_PACKET_MAX_AGE_MS) {
        packet_tx.pop();
        packet_tx_part = 0;
        ++packet_status.expired;
        ++packet_status.dropped;
    }
    while (packet_rx.count && age_ms(now, packet_rx.front().time) >= SRNOS_CAN_LINK_PACKET_MAX_AGE_MS) {
        packet_rx.pop();
        ++packet_status.expired;
        ++packet_status.dropped;
    }
    if (packet_rx_pending) {
        if (age_ms(now, packet_assembly.time) >= SRNOS_CAN_LINK_PACKET_MAX_AGE_MS) {
            retire_packet_rx();
            ++packet_status.expired;
            ++packet_status.dropped;
        } else if (age_ms(now, packet_rx_started) >= PacketAssemblyMs) {
            retire_packet_rx();
            ++packet_status.partial_timeouts;
            ++packet_status.dropped;
        }
    }
    packet_status.tx_depth = uint8_t(packet_tx.count);
    packet_status.rx_depth = uint8_t(packet_rx.count);
}
static void trace(uint8_t stage, const Sample &s, int32_t delay = 0, uint32_t uncertainty = 0) {
    Guard g;
    const Record &r = engine.Records()[s.record];
    auto &t = traces[trace_sequence % 64];
    t = {};
    t.sequence = ++trace_sequence;
    t.local_time_us = s.time_us;
    t.generation = status.generation;
    t.can_id = r.kind == RecordKind::Stop ? r.stop.id : r.route.id;
    t.delay_us = delay;
    t.uncertainty_us = uncertainty;
    t.source_sequence = s.sequence;
    t.stage = stage;
    t.channel = r.channel;
    t.length = r.kind == RecordKind::Stop ? r.stop.dlc : r.route.length;
    t.record_tag = s.record + 1;
    std::memcpy(t.data, s.data, t.length);
}
static void announce(SRNOS_CANLinkEventKind kind) {
    Guard g;
    latest_event = {status.generation, kind, reset_reason, engine.Session(), 0, 0};
    ++event_serial;
}
static void reset_remote() {
    for (unsigned bus = 1; bus <= 4; ++bus)
        if (remote_mask & (1u << (bus - 1)))
            SRNOS_CANRouterCoreResetRemote(uint8_t(0x80u + bus));
}
static bool matches(const SRNOS_CANRouteDescriptor &r, const SRNOS_CANFrame &f) {
    return r.id == f.id && r.flags == f.flags && r.length == f.dlc &&
           (!r.match_mask || (f.data[r.match_offset] & r.match_mask) == r.match_value);
}
static bool group_payload_valid(const Record &r, const uint8_t *data) {
    if (r.route.group_slot == SRNOS_CAN_ROUTE_RAW_SLOT)
        return true;
    uint8_t slots = 0;
    for (size_t i = 0; i < engine.RecordCount(); ++i) {
        const Record &other = engine.Records()[i];
        if (other.kind == RecordKind::Business && other.channel == r.channel &&
            other.route.direction == SRNOS_CAN_ROUTE_TX && other.route.id == r.route.id &&
            other.route.flags == r.route.flags && other.route.group_slot < 4)
            slots |= uint8_t(1u << other.route.group_slot);
    }
    for (unsigned slot = 0; slot < 4; ++slot)
        if (!(slots & (1u << slot)) && (data[2 * slot] || data[2 * slot + 1]))
            return false;
    return true;
}
static bool predicates_overlap(const SRNOS_CANRouteDescriptor &a, const SRNOS_CANRouteDescriptor &b) {
    return !a.match_mask || !b.match_mask || a.match_offset != b.match_offset ||
           !((a.match_value ^ b.match_value) & a.match_mask & b.match_mask);
}
static bool valid_map(const Record *records, size_t count) {
    bool have_stream = false, have_packet = false;
    for (size_t i = 0; i < count; ++i) {
        const Record &a = records[i];
        if (a.kind == RecordKind::Packet) {
            if (have_packet || !packet_bound || a.channel || !a.entity ||
                a.packet.kind != packet_binding.kind || a.packet.port < 1 || a.packet.port > 5 ||
                a.packet.port != packet_binding.requested_port || a.packet.flags != packet_binding.flags)
                return false;
            for (size_t j = 0; j < count; ++j)
                if (j != i && records[j].entity == a.entity)
                    return false;
            have_packet = true;
            continue;
        }
        if (a.kind == RecordKind::Stream) {
            if (have_stream || !stream_bound || a.channel || !a.entity ||
                a.stream.kind != stream_binding.kind || !a.stream.period_ms || a.stream.period_ms > 10 ||
                stream_binding.requested_period_ms != a.stream.period_ms)
                return false;
            for (size_t j = 0; j < count; ++j)
                if (j != i && records[j].entity == a.entity)
                    return false;
            have_stream = true;
            continue;
        }
        bool paired = false;
        for (size_t j = 0; j < count; ++j) {
            const Record &b = records[j];
            if (!can_record(b))
                continue;
            if (a.channel != b.channel || a.entity != b.entity || a.kind == b.kind)
                continue;
            const Record &tx = a.kind == RecordKind::Business ? a : b;
            const Record &stop = a.kind == RecordKind::Stop ? a : b;
            if (tx.route.direction != SRNOS_CAN_ROUTE_TX)
                continue;
            if (tx.route.id != stop.stop.id || tx.route.flags != stop.stop.flags)
                return false;
            if (tx.route.group_slot != SRNOS_CAN_ROUTE_RAW_SLOT)
                for (unsigned k = 0; k < stop.stop.dlc; ++k)
                    if (stop.stop.data[k])
                        return false;
            /* DM velocity commands are 4 B while its disable/event is 8 B.
             * Every TX entity needs STOP; STOP itself must match at least one
             * TX envelope, not necessarily every periodic payload length. */
            if (a.kind == RecordKind::Business || tx.route.length == stop.stop.dlc)
                paired = true;
        }
        if ((a.kind == RecordKind::Stop || a.route.direction == SRNOS_CAN_ROUTE_TX) && !paired)
            return false;
        for (size_t j = 0; j < i; ++j) {
            const Record &b = records[j];
            if (a.entity == b.entity && a.channel != b.channel)
                return false;
            if (!can_record(b))
                continue;
            if (a.kind == RecordKind::Stop || b.kind == RecordKind::Stop) {
                if (a.kind == b.kind && a.entity == b.entity)
                    return false;
                continue;
            }
            if (a.channel != b.channel || a.route.id != b.route.id || a.route.flags != b.route.flags ||
                a.route.direction != b.route.direction)
                continue;
            if (a.route.direction == SRNOS_CAN_ROUTE_RX) {
                if (a.route.length == b.route.length && predicates_overlap(a.route, b.route))
                    return false;
            } else if (a.route.group_slot != SRNOS_CAN_ROUTE_RAW_SLOT ||
                       b.route.group_slot != SRNOS_CAN_ROUTE_RAW_SLOT) {
                if (a.route.group_slot == SRNOS_CAN_ROUTE_RAW_SLOT ||
                    b.route.group_slot == SRNOS_CAN_ROUTE_RAW_SLOT ||
                    a.route.group_slot == b.route.group_slot)
                    return false;
            } else if (a.entity != b.entity || a.route.delivery == b.route.delivery)
                return false;
        }
    }
    return true;
}
struct Manifest {
    Record records[MaxRecords];
    size_t count;
    uint8_t next_entity, channels[4][SRNOS_CAN_REMOTE_MAX_ADAPTERS];
};
static bool describe(SRNOS_CANChannel ch, uint8_t adapter, const SRNOS_CANRouteDescriptor *route,
                     void *user) {
    auto &m = *static_cast<Manifest *>(user);
    const unsigned bus = unsigned(ch) - 0x81u;
    if (bus >= 4 || adapter >= SRNOS_CAN_REMOTE_MAX_ADAPTERS || m.count == MaxRecords)
        return false;
    uint8_t &entity = m.channels[bus][adapter];
    if (!entity)
        entity = ++m.next_entity;
    source_adapter[entity - 1u] = adapter;
    auto &r = m.records[m.count++];
    r.channel = uint8_t(bus + 1);
    r.entity = entity;
    r.kind = RecordKind::Business;
    r.route = *route;
    remote_mask |= uint8_t(1u << bus);
    return true;
}
static bool describe_stop(SRNOS_CANChannel ch, uint8_t adapter, const SRNOS_CANFrame *frame, void *user) {
    auto &m = *static_cast<Manifest *>(user);
    const unsigned bus = unsigned(ch) - 0x81u;
    if (bus >= 4 || adapter >= SRNOS_CAN_REMOTE_MAX_ADAPTERS || m.count == MaxRecords ||
        !m.channels[bus][adapter])
        return false;
    auto &r = m.records[m.count++];
    r.channel = uint8_t(bus + 1);
    r.entity = m.channels[bus][adapter];
    r.kind = RecordKind::Stop;
    r.stop = *frame;
    return true;
}
static bool remote_start(SRNOS_CANChannel) {
    return true;
}
static uint8_t remote_free(SRNOS_CANChannel) {
    Guard g;
    return ready ? uint8_t(SampleCapacity - samples.count) : 0;
}
static bool remote_push(SRNOS_CANChannel ch, const SRNOS_CANFrame *frame, SRNOS_CANRouterTxClass cls) {
    if (!frame)
        return false;
    Guard g;
    if (!ready)
        return false;
    const Record *rs = engine.Records();
    int index = -1;
    const uint8_t delivery =
        cls == SRNOS_CAN_ROUTER_TX_CLASS_URGENT ? SRNOS_CAN_ROUTE_EVENT : SRNOS_CAN_ROUTE_PERIODIC;
    for (size_t i = 0; i < engine.RecordCount(); ++i)
        if (rs[i].kind == RecordKind::Business && rs[i].channel == ch - 0x80u &&
            rs[i].route.direction == SRNOS_CAN_ROUTE_TX && rs[i].route.delivery == delivery &&
            matches(rs[i].route, *frame)) {
            index = int(i);
            break;
        }
    /* Raw DJI one-shots still use its declared periodic group envelope. */
    if (index < 0 && delivery == SRNOS_CAN_ROUTE_EVENT)
        for (size_t i = 0; i < engine.RecordCount(); ++i)
            if (rs[i].kind == RecordKind::Business && rs[i].channel == ch - 0x80u &&
                rs[i].route.direction == SRNOS_CAN_ROUTE_TX &&
                rs[i].route.delivery == SRNOS_CAN_ROUTE_PERIODIC && matches(rs[i].route, *frame)) {
                index = int(i);
                break;
            }
    if (index < 0 || !group_payload_valid(rs[index], frame->data))
        return false;
    /* A grouped native frame is only packaging: each declared slot has its
     * own source sequence, lease and reset generation on the link. */
    Sample batch[4]{};
    unsigned count = 0;
    for (size_t i = size_t(index); i < engine.RecordCount(); ++i) {
        const auto &r = rs[i];
        if (r.kind != RecordKind::Business || r.channel != ch - 0x80u ||
            r.route.direction != SRNOS_CAN_ROUTE_TX || !matches(r.route, *frame) ||
            r.route.delivery != rs[index].route.delivery)
            continue;
        if (i != size_t(index) && (rs[index].route.group_slot == SRNOS_CAN_ROUTE_RAW_SLOT ||
                                   r.route.group_slot == SRNOS_CAN_ROUTE_RAW_SLOT))
            continue;
        if (!device_open(r.entity))
            continue;
        if (count == 4)
            return false;
        auto &s = batch[count++];
        s.record = uint8_t(i);
        s.time = SRNOS_TimeMs();
        s.time_us = micros();
        s.sequence = uint16_t(source_seq[i] + 1u);
        s.device_generation = devices[r.entity - 1u].status.generation;
        if (r.route.group_slot < 4)
            std::memcpy(s.data + 2u * r.route.group_slot, frame->data + 2u * r.route.group_slot, 2);
        else
            std::memcpy(s.data, frame->data, frame->dlc);
    }
    const bool event = rs[index].route.delivery == SRNOS_CAN_ROUTE_EVENT;
    if (count > (event ? EventCapacity - events.count : SampleCapacity - samples.count))
        return false;
    for (unsigned i = 0; i < count; ++i) {
        const auto &s = batch[i];
        if (event)
            (void)events.push(s);
        else
            (void)samples.push(s);
        source_seq[s.record] = s.sequence;
        trace(SRNOS_CAN_LINK_TRACE_MASTER_COMMAND, s);
    }
    if (count)
        wake();
    /* An isolated device must not hold up another adapter's poll/commit. */
    return true;
}
static void remote_signal(SRNOS_CANChannel) {
    wake();
}
static const SRNOS_CANRouterBackendOps remote_ops = {remote_start,  remote_free,  remote_push,
                                                     remote_signal, SRNOS_TimeMs, nullptr};

static bool push(const Frame &frame) {
    Guard g;
    if (inflight >= 2 || !SRNOS_FDCANIsReady(config.local_controller))
        return false;
    if (frame.data[1] >= uint8_t(Type::Data) && frame.data[1] <= uint8_t(Type::EventAck) && !ready)
        return false;
    if ((frame.data[1] == uint8_t(Type::StreamFirst) || frame.data[1] == uint8_t(Type::StreamSecond)) &&
        !ready)
        return false;
    if (frame.data[1] == uint8_t(Type::Packet) && !packet_ready())
        return false;
    if (!SRNOS_FDCANTxPushFD(config.local_controller, &frame))
        return false;
    ++inflight;
    ++status.tx_packets;
    const unsigned dlc = dlc_index(frame.length);
    if (dlc < 16)
        ++traffic.tx_dlc_frames[dlc];
    return true;
}
static void fault(Failure why) {
    Guard g;
    ready = false;
    engine.ForceFault(why);
}
#include "link_isolation_internal.h"
static void clean_fault(uint32_t now) {
    {
        Guard g;
        ready = false;
        if (fault_cleaned)
            return;
        fault_cleaned = true;
        device_session = 0;
        for (auto &consumer : consumers)
            consumer.device_pending = 0;
        transport_announced = false;
        samples.clear();
        events.clear();
        received.clear();
        event_active = false;
        time_waiting = false;
        status.time_synchronized = false;
        ++status.generation;
        ++status.reset_count;
        reset_reason = static_cast<SRNOS_CANLinkFailure>(engine.GetFailure());
        reconnect_at = now + 50;
    }
    reset_remote();
    SRNOS_FDCANAbortPending(config.local_controller);
    reset_stream();
    reset_packet();
    announce(SRNOS_CAN_LINK_EVENT_RESET_REQUIRED);
}
static void publish() {
    Guard g;
    if (engine.Ready())
        initialize_devices();
    for (size_t i = 0; i < engine.RecordCount(); ++i)
        if (engine.Records()[i].kind == RecordKind::Stream)
            stream_status.period_ms = engine.Records()[i].stream.period_ms;
    packet_record = 0;
    for (size_t i = 0; i < engine.RecordCount(); ++i)
        if (engine.Records()[i].kind == RecordKind::Packet) {
            packet_record = uint8_t(i + 1);
            packet_status.kind = engine.Records()[i].packet.kind;
            packet_status.port = engine.Records()[i].packet.port;
        }
    status.consumer_pending = 0;
    for (unsigned i = 0; i < consumer_count; ++i)
        if (consumers[i].acknowledged != status.generation)
            ++status.consumer_pending;
    if (engine.Ready() && !fault_cleaned) {
        if (!transport_announced) {
            transport_announced = true;
            announce(SRNOS_CAN_LINK_EVENT_TRANSPORT_READY);
        }
        if (!ready && !status.consumer_pending) {
            /* A setter may have run while the consumer was resetting. Clear
             * all cached output again immediately before opening the gate. */
            reset_remote();
            ready = true;
            announce(SRNOS_CAN_LINK_EVENT_BUSINESS_READY);
        }
    } else
        ready = false;
    status.business_ready = ready;
    status.state = static_cast<SRNOS_CANLinkState>(engine.GetState());
    status.failure = static_cast<SRNOS_CANLinkFailure>(engine.GetFailure());
    status.session = engine.Session();
    status.map_hash = engine.MapHash();
    status.record_count = uint32_t(engine.RecordCount());
    status.tx_inflight = inflight;
    status.sample_depth = samples.count;
    status.rx_depth = received.count;
    stream_status.session = engine.Session();
    stream_status.generation = status.generation;
    stream_status.active = ready && stream_status.period_ms != 0;
    packet_status.session = engine.Session();
    packet_status.generation = status.generation;
    packet_status.active = packet_ready();
    packet_status.tx_depth = uint8_t(packet_tx.count);
    packet_status.rx_depth = uint8_t(packet_rx.count);
}
static void restart(uint32_t now) {
    if (!fault_cleaned || !engine.CanRestart())
        return;
    if (!elapsed(now, reconnect_at) || !SRNOS_FDCANIsReady(config.local_controller) ||
        SRNOS_FDCANHasPending(config.local_controller))
        return;
    Guard g;
    /* Cancellation completion has no TX event. Reset credits only once the
     * hardware reports no pending request, never merely on abort request. */
    inflight = 0;
    received.clear();
    samples.clear();
    events.clear();
    std::memset(source_seq, 0, sizeof(source_seq));
    std::memset(sink_seen, 0, sizeof(sink_seen));
    active_event = {};
    data_seen = false;
    data_sequence = event_sequence = 0;
    time_next = now;
    time_waiting = false;
    uint64_t token = engine.BootId() + UINT64_C(0x9e3779b97f4a7c15) * (++attempt_counter);
    if (!token)
        token = ++attempt_counter;
    if (engine.Restart(token, now)) {
        fault_cleaned = false;
        ++status.reconnect_count;
    }
}
static bool tail_zero(const Frame &f, size_t end) {
    for (size_t i = end; i < f.length; ++i)
        if (f.data[i])
            return false;
    return true;
}
static bool measurement(const Received &rx, uint32_t now) {
    Header h{};
    if (!DecodeHeader(rx.frame, h))
        return false;
    if (h.type != Type::TimeRequest && h.type != Type::TimeResponse && h.type != Type::AppliedReceipt)
        return false;
    if (!engine.Ready() || h.session != engine.Session()) {
        ++status.session_rejects;
        return true;
    }
    const auto &f = rx.frame;
    if (h.type == Type::TimeResponse && f.length >= 24 && tail_zero(f, 24)) {
        if (!time_waiting || h.sequence != time_sequence || get32(f.data + 12) != time_sent)
            return true;
        time_waiting = false;
        const uint32_t t2 = get32(f.data + 16), t3 = get32(f.data + 20);
        const int64_t rtt = int64_t(int32_t(rx.time_us - time_sent)) - int32_t(t3 - t2);
        if (rtt < 0 || rtt > 20000)
            return true;
        /* Modular midpoint also works when the board offset straddles the
         * signed half-cycle boundary; averaging two signed deltas does not. */
        const int32_t offset = int32_t(uint32_t(t2 - time_sent) - uint32_t(rtt / 2));
        /* Replace the estimate each exchange; uncertainty includes software
         * timestamp placement. Never extrapolate an old best RTT indefinitely. */
        status.remote_clock_offset_us = offset;
        status.time_rtt_us = uint32_t(rtt);
        status.time_uncertainty_us = uint32_t((rtt + 1) / 2) + 10u;
        status.time_synchronized = true;
        time_valid_at = now;
        return true;
    }
    if (h.type == Type::AppliedReceipt && f.length >= 28 && tail_zero(f, 28)) {
        if (!status.time_synchronized || age_ms(now, time_valid_at) > 300)
            return true;
        const uint8_t tag = f.data[12], stage = f.data[13];
        const uint16_t seq = get16(f.data + 14);
        if (!tag || tag > engine.RecordCount() ||
            (stage != SRNOS_CAN_LINK_TRACE_ROUTER_COMMAND && stage != SRNOS_CAN_LINK_TRACE_ROUTER_FEEDBACK))
            return true;
        const auto &r = engine.Records()[tag - 1];
        if (r.kind != RecordKind::Business)
            return true;
        const uint8_t wanted = stage == SRNOS_CAN_LINK_TRACE_ROUTER_COMMAND
                                   ? SRNOS_CAN_LINK_TRACE_MASTER_COMMAND
                                   : SRNOS_CAN_LINK_TRACE_MASTER_FEEDBACK;
        const uint8_t measured = stage == SRNOS_CAN_LINK_TRACE_ROUTER_COMMAND
                                     ? SRNOS_CAN_LINK_TRACE_COMMAND_DELAY
                                     : SRNOS_CAN_LINK_TRACE_FEEDBACK_DELAY;
        for (unsigned i = 0; i < 64 && i < trace_sequence; ++i) {
            const auto &t = traces[(trace_sequence - 1 - i) % 64];
            if (t.generation == status.generation && t.stage == measured && t.record_tag == tag &&
                t.source_sequence == seq && !std::memcmp(t.data, f.data + 20, r.route.length))
                return true;
            if (t.generation != status.generation || t.stage != wanted || t.record_tag != tag ||
                t.source_sequence != seq || std::memcmp(t.data, f.data + 20, r.route.length))
                continue;
            const uint32_t remote = get32(f.data + 16),
                           translated = t.local_time_us + uint32_t(status.remote_clock_offset_us);
            const int32_t delay = stage == SRNOS_CAN_LINK_TRACE_ROUTER_COMMAND ? int32_t(remote - translated)
                                                                               : int32_t(translated - remote);
            Sample s{};
            s.record = tag - 1;
            s.sequence = seq;
            s.time_us = t.local_time_us;
            std::memcpy(s.data, t.data, r.route.length);
            trace(stage == SRNOS_CAN_LINK_TRACE_ROUTER_COMMAND ? SRNOS_CAN_LINK_TRACE_COMMAND_DELAY
                                                               : SRNOS_CAN_LINK_TRACE_FEEDBACK_DELAY,
                  s, delay, status.time_uncertainty_us + age_ms(now, time_valid_at));
            break;
        }
        return true;
    }
    ++status.invalid_packets;
    return true;
}
static bool transmit_measurement(uint32_t now) {
    Frame frame{};
    uint8_t body[16]{};
    if (elapsed(now, time_next)) {
        const uint32_t stamp = micros();
        put32(body, stamp);
        EncodeFrame(Type::TimeRequest, uint16_t(time_sequence + 1), engine.Session(), body, 4, frame);
        if (!push(frame))
            return false;
        ++time_sequence;
        time_sent = stamp;
        time_waiting = true;
        time_next = now + 100;
        return true;
    }
    return false;
}
static void expire_stream(uint32_t now) {
    if (stream_rx_pending && age_ms(now, stream_rx_started) >= StreamDeadlineMs) {
        stream_rx_last = stream_rx_sequence;
        stream_rx_seen = true;
        stream_rx_pending = false;
        stream_rx_parts = 0;
        ++stream_status.partial_timeouts;
        ++stream_status.dropped;
    }
}
static bool stream_receive(const Received &rx, uint32_t now) {
    Header h{};
    if (!DecodeHeader(rx.frame, h))
        return false;
    if (h.type != Type::StreamFirst && h.type != Type::StreamSecond)
        return false;
    if (!ready || h.session != engine.Session()) {
        ++status.session_rejects;
        return true;
    }
    if (!stream_status.active || !stream_binding.receive || rx.frame.length != 64) {
        ++stream_status.invalid;
        return true;
    }
    ++stream_status.rx_frames;
    expire_stream(now);
    if (age_ms(now, rx.time) >= StreamDeadlineMs) {
        ++stream_status.dropped;
        return true;
    }
    if (stream_rx_seen && !newer(h.sequence, stream_rx_last))
        return true;
    if (!stream_rx_pending || h.sequence != stream_rx_sequence) {
        if (stream_rx_pending) {
            if (!newer(h.sequence, stream_rx_sequence))
                return true;
            ++stream_status.dropped;
        }
        stream_rx_pending = true;
        stream_rx_sequence = h.sequence;
        stream_rx_started = rx.time;
        stream_rx_parts = 0;
    }
    const uint8_t bit = h.type == Type::StreamFirst ? 1u : 2u;
    const size_t offset = bit == 1 ? 0 : 52;
    if (stream_rx_parts & bit) {
        if (std::memcmp(stream_rx_payload + offset, rx.frame.data + HeaderBytes, 52)) {
            ++stream_status.invalid;
            ++stream_status.dropped;
            stream_rx_pending = false;
            stream_rx_parts = 0;
            stream_rx_seen = true;
            stream_rx_last = h.sequence;
        }
        return true;
    }
    std::memcpy(stream_rx_payload + offset, rx.frame.data + HeaderBytes, 52);
    stream_rx_parts |= bit;
    if (stream_rx_parts != 3)
        return true;
    stream_rx_pending = false;
    stream_rx_parts = 0;
    stream_rx_seen = true;
    stream_rx_last = h.sequence;
    SRNOS_CANLinkStreamContext context{};
    context.session = engine.Session();
    context.generation = status.generation;
    context.received_us = SRNOS_TimeUs();
    context.clock_synchronized = status.time_synchronized && age_ms(now, time_valid_at) <= 300;
    context.remote_clock_offset_us = status.remote_clock_offset_us;
    context.uncertainty_us = status.time_uncertainty_us + age_ms(now, time_valid_at);
    stream_binding.receive(stream_rx_payload, &context);
    Guard g;
    ++stream_status.rx_samples;
    stream_status.rx_token = h.sequence;
    stream_status.rx_crc = stream_crc(stream_rx_payload);
    return true;
}
static uint8_t packet_frame_length(size_t bytes) {
    constexpr uint8_t lengths[] = {12, 16, 20, 24, 32, 48, 64};
    for (uint8_t length : lengths)
        if (length >= bytes)
            return length;
    return 0;
}
static bool packet_receive(const Received &rx, uint32_t now) {
    Header h{};
    if (!DecodeHeader(rx.frame, h) || h.type != Type::Packet)
        return false;
    Guard g;
    if (!packet_ready() || h.session != engine.Session()) {
        ++status.session_rejects;
        return true;
    }
    ++packet_status.rx_frames;
    expire_packet(now);
    const Frame &frame = rx.frame;
    if (frame.length < HeaderBytes + PacketFragmentHeaderBytes) {
        ++packet_status.invalid;
        return true;
    }
    const uint8_t *body = frame.data + HeaderBytes;
    const uint16_t length = get16(body + 2);
    const size_t offset = size_t(body[1]) * PacketFragmentBytes;
    if (body[0] != packet_record || !length || length > SRNOS_CAN_LINK_PACKET_MAX_BYTES || offset >= length) {
        ++packet_status.invalid;
        return true;
    }
    const size_t bytes =
        size_t(length) - offset > PacketFragmentBytes ? PacketFragmentBytes : size_t(length) - offset;
    const size_t end = HeaderBytes + PacketFragmentHeaderBytes + bytes;
    if (frame.length != packet_frame_length(end) || !tail_zero(frame, end)) {
        ++packet_status.invalid;
        return true;
    }
    if (packet_rx_seen && !newer(h.sequence, packet_rx_last)) {
        if (h.sequence == packet_rx_last)
            ++packet_status.duplicates;
        else
            ++packet_status.out_of_order;
        return true;
    }
    if (packet_rx_pending && h.sequence != packet_assembly.sequence) {
        if (!newer(h.sequence, packet_assembly.sequence)) {
            ++packet_status.out_of_order;
            return true;
        }
        /* The sender never interleaves packets. A newer token supersedes an
         * incomplete older packet; do not concatenate bytes across tokens. */
        retire_packet_rx();
        ++packet_status.dropped;
    }
    const uint32_t age = uint32_t(body[4]) + age_ms(now, rx.time);
    if (age >= SRNOS_CAN_LINK_PACKET_MAX_AGE_MS) {
        packet_assembly.sequence = h.sequence;
        retire_packet_rx();
        ++packet_status.expired;
        ++packet_status.dropped;
        return true;
    }
    if (!packet_rx_pending) {
        packet_rx_pending = true;
        packet_rx_parts = 0;
        packet_rx_started = rx.time;
        packet_assembly.length = length;
        packet_assembly.sequence = h.sequence;
        packet_assembly.time = now - age;
    } else if (packet_assembly.length != length) {
        retire_packet_rx();
        ++packet_status.invalid;
        ++packet_status.dropped;
        return true;
    }
    /* Per-fragment queue age is modulo-clock independent. Keep the oldest
     * estimate so reception or Read cannot make stale bytes young again. */
    if (age > age_ms(now, packet_assembly.time))
        packet_assembly.time = now - age;
    const uint8_t bit = uint8_t(1u << body[1]);
    if (packet_rx_parts & bit) {
        if (std::memcmp(packet_assembly.data + offset, body + PacketFragmentHeaderBytes, bytes)) {
            retire_packet_rx();
            ++packet_status.invalid;
            ++packet_status.dropped;
        } else
            ++packet_status.duplicates;
        return true;
    }
    std::memcpy(packet_assembly.data + offset, body + PacketFragmentHeaderBytes, bytes);
    packet_rx_parts |= bit;
    const unsigned parts = (unsigned(length) + PacketFragmentBytes - 1u) / PacketFragmentBytes;
    if (packet_rx_parts == uint8_t((1u << parts) - 1u)) {
        if (packet_rx.push(packet_assembly)) {
            ++packet_status.rx_packets;
            packet_status.rx_token = h.sequence;
        } else {
            ++packet_status.rx_full;
            ++packet_status.dropped;
        }
        retire_packet_rx();
        packet_status.rx_depth = uint8_t(packet_rx.count);
    }
    return true;
}
static bool transmit_packet(uint32_t now) {
    Guard g;
    if (!packet_ready() || !elapsed(now, packet_send_after))
        return false;
    expire_packet(now);
    if (!packet_tx.count)
        return false;
    const Packet &packet = packet_tx.front();
    const size_t offset = size_t(packet_tx_part) * PacketFragmentBytes;
    const size_t bytes = size_t(packet.length) - offset > PacketFragmentBytes
                             ? PacketFragmentBytes
                             : size_t(packet.length) - offset;
    uint8_t body[52]{};
    body[0] = packet_record;
    body[1] = packet_tx_part;
    put16(body + 2, packet.length);
    body[4] = uint8_t(age_ms(now, packet.time));
    std::memcpy(body + PacketFragmentHeaderBytes, packet.data + offset, bytes);
    Frame frame{};
    if (!EncodeFrame(Type::Packet, packet.sequence, engine.Session(), body, PacketFragmentHeaderBytes + bytes,
                     frame) ||
        !push(frame))
        return false;
    ++packet_status.tx_frames;
    packet_send_after = now + 1u;
    if (offset + bytes == packet.length) {
        ++packet_status.tx_packets;
        packet_status.tx_token = packet.sequence;
        packet_tx.pop();
        packet_tx_part = 0;
        packet_status.tx_depth = uint8_t(packet_tx.count);
    } else
        ++packet_tx_part;
    return true;
}
struct Parsed {
    Sample sample;
    uint8_t age;
    bool valid;
};
static void business(const Received &rx, uint32_t now) {
    Header h{};
    if (!DecodeHeader(rx.frame, h)) {
        ++status.invalid_packets;
        return;
    }
    if (!ready || h.session != engine.Session()) {
        ++status.session_rejects;
        return;
    }
    const Frame &f = rx.frame;
    if (h.type == Type::EventAck || h.type == Type::EventReject) {
        const bool rejected = h.type == Type::EventReject;
        const size_t end = rejected ? 20u : 16u;
        if (f.length < end || !tail_zero(f, end) || (!rejected && f.data[15] != 0)) {
            ++status.invalid_packets;
            return;
        }
        if (event_active && get16(f.data + 12) == event_sequence && f.data[14] == active_event.record + 1u &&
            (!rejected || get32(f.data + 16) == active_event.device_generation)) {
            const uint8_t entity = engine.Records()[active_event.record].entity;
            event_active = false;
            if (rejected) {
                ++status.event_timeouts;
                isolate_device(entity, SRNOS_CAN_LINK_DEVICE_REASON_EVENT, now);
            } else
                ++status.event_acked;
        }
        return;
    }
    if (h.type != Type::Data || f.length < 13) {
        ++status.invalid_packets;
        return;
    }
    const unsigned count = f.data[12];
    Parsed parsed[4]{};
    size_t offset = 13;
    if (!count || count > 4) {
        ++status.invalid_packets;
        return;
    }
    const Record *rs = engine.Records();
    for (unsigned i = 0; i < count; ++i) {
        if (offset + 8 > f.length || !f.data[offset] || f.data[offset] > engine.RecordCount()) {
            ++status.invalid_packets;
            return;
        }
        auto &p = parsed[i];
        p.valid = true;
        p.sample.record = uint8_t(f.data[offset] - 1u);
        p.sample.sequence = get16(f.data + offset + 1);
        p.age = f.data[offset + 3];
        p.sample.device_generation = get32(f.data + offset + 4);
        offset += 8;
        const Record &r = rs[p.sample.record];
        if (r.kind != RecordKind::Business || offset + r.route.length > f.length) {
            ++status.invalid_packets;
            return;
        }
        if (r.route.direction != SRNOS_CAN_ROUTE_RX || r.route.delivery != SRNOS_CAN_ROUTE_PERIODIC)
            p.valid = false;
        for (unsigned j = 0; j < i; ++j)
            if (rs[parsed[j].sample.record].entity == r.entity)
                p.valid = false;
        std::memcpy(p.sample.data, f.data + offset, r.route.length);
        offset += r.route.length;
        if (r.route.match_mask &&
            (p.sample.data[r.route.match_offset] & r.route.match_mask) != r.route.match_value)
            p.valid = false;
        if (!p.valid)
            ++status.invalid_packets;
    }
    if (!tail_zero(f, offset)) {
        ++status.invalid_packets;
        return;
    }
    if (data_seen && !newer(h.sequence, last_data_sequence))
        return;
    for (unsigned i = 0; i < count; ++i) {
        auto &p = parsed[i];
        const Record &r = rs[p.sample.record];
        const unsigned idx = p.sample.record;
        auto &d = devices[r.entity - 1u];
        const uint32_t age = uint32_t(p.age) + age_ms(now, rx.time);
        if (!p.valid || age >= SampleTtlMs || p.sample.device_generation != d.status.generation) {
            ++status.sample_dropped;
            ++d.status.rejected_samples;
            continue;
        }
        if (sink_seen[idx] && !newer(p.sample.sequence, sink_seq[idx]))
            continue;
        const bool gap = sink_seen[idx] && p.sample.sequence != uint16_t(sink_seq[idx] + 1u);
        if (gap)
            ++status.sample_gaps;
        p.sample.time_us = micros();
        SRNOS_CANFrame frame{};
        frame.id = r.route.id;
        frame.flags = r.route.flags;
        frame.dlc = r.route.length;
        std::memcpy(frame.data, p.sample.data, r.route.length);
        if (gap) {
            ++status.feedback_gaps;
            SRNOS_CANRouterCoreNoteRxGap(uint8_t(0x80u + r.channel), &frame);
        }
        SRNOS_CANRouterCoreOnRxFrame(uint8_t(0x80u + r.channel), &frame, now - age);
        trace(SRNOS_CAN_LINK_TRACE_MASTER_FEEDBACK, p.sample);
        sink_seen[idx] = true;
        sink_seq[idx] = p.sample.sequence;
        ++status.rx_samples;
    }
    data_seen = true;
    last_data_sequence = h.sequence;
}
static size_t append(uint8_t *body, size_t offset, const Sample &sample, uint32_t now) {
    const auto &r = engine.Records()[sample.record].route;
    body[offset++] = uint8_t(sample.record + 1);
    put16(body + offset, sample.sequence);
    offset += 2;
    body[offset++] = uint8_t(age_ms(now, sample.time));
    put32(body + offset, sample.device_generation);
    offset += 4;
    std::memcpy(body + offset, sample.data, r.length);
    return offset + r.length;
}
static bool transmit_business(uint32_t now) {
    Frame frame{};
    uint8_t body[52]{};
    if (!event_active) {
        /* An event never attempted has a known non-delivery outcome. Its
         * queue age must not reset an otherwise healthy peer device. */
        while (events.count && age_ms(now, events.front().time) >= SampleTtlMs) {
            ++status.event_timeouts;
            ++devices[engine.Records()[events.front().record].entity - 1u].status.event_failures;
            events.pop();
        }
        Guard g;
        if (events.count) {
            active_event = events.front();
            events.pop();
            event_active = true;
            ++event_sequence;
            event_started = now;
            event_next = now;
        }
    }
    if (event_active && elapsed(now, event_next)) {
        if (age_ms(now, event_started) >= EventDeadlineMs || age_ms(now, active_event.time) >= SampleTtlMs) {
            ++status.event_timeouts;
            isolate_device(engine.Records()[active_event.record].entity, SRNOS_CAN_LINK_DEVICE_REASON_EVENT,
                           now);
            event_active = false;
            return false;
        }
        body[0] = 1;
        const size_t length = append(body, 1, active_event, now);
        EncodeFrame(Type::Event, event_sequence, engine.Session(), body, length, frame);
        if (!push(frame))
            return false;
        if (event_next != event_started)
            ++status.event_retries;
        else
            ++status.tx_samples;
        event_next = now + EventRetryMs;
        return true;
    }
    Guard g;
    while (samples.count && age_ms(now, samples.front().time) >= SampleTtlMs) {
        samples.pop();
        ++status.sample_dropped;
    }
    if (!samples.count)
        return false;
    /* FIFO preserves samples. Repeated entities end this packet rather than
     * overwriting older feedback or duplicating an entity in a large frame. */
    unsigned count = 0;
    size_t length = 1;
    uint8_t entities[4]{};
    while (count < samples.count && count < 4) {
        const auto &s = samples.values[(samples.head + count) % SampleCapacity];
        const Record &r = engine.Records()[s.record];
        bool repeat = false;
        for (unsigned j = 0; j < count; ++j)
            repeat |= entities[j] == r.entity;
        if (repeat || length + 8 + r.route.length > 52)
            break;
        if (age_ms(now, s.time) >= SampleTtlMs)
            break;
        entities[count] = r.entity;
        length = append(body, length, s, now);
        ++count;
    }
    if (!count)
        return false;
    body[0] = uint8_t(count);
    EncodeFrame(Type::Data, uint16_t(data_sequence + 1u), engine.Session(), body, length, frame);
    if (!push(frame))
        return false;
    ++data_sequence;
    status.tx_samples += count;
    while (count--) {
        samples.pop();
    }
    return true;
}
} // namespace SRNOS::CAN::Link::Detail

using namespace SRNOS::CAN::Link;
using namespace SRNOS::CAN::Link::Detail;
extern "C" bool SRNOS_CANLinkPrepare(void) {
    if (prepared)
        return false;
    config = *SRNOS_CANLinkDeclaredConfig();
    if (config.role == SRNOS_CAN_LINK_DISABLED) {
        prepared = true;
        return true;
    }
    Manifest manifest{};
    std::memset(source_adapter, 0xff, sizeof(source_adapter));
    if (!SRNOS_CANRouterCoreVisitRemoteDescriptors(describe, &manifest) ||
        !SRNOS_CANRouterCoreVisitRemoteStops(describe_stop, &manifest))
        return false;
    if (stream_bound && stream_binding.requested_period_ms) {
        if (manifest.count == MaxRecords)
            return false;
        auto &r = manifest.records[manifest.count++];
        r.kind = RecordKind::Stream;
        r.channel = 0;
        r.entity = ++manifest.next_entity;
        r.stream = {stream_binding.kind, stream_binding.requested_period_ms};
    }
    if (packet_bound) {
        if (manifest.count == MaxRecords)
            return false;
        auto &r = manifest.records[manifest.count++];
        r.kind = RecordKind::Packet;
        r.channel = 0;
        r.entity = ++manifest.next_entity;
        r.packet = {packet_binding.kind, packet_binding.requested_port, packet_binding.flags};
    }
    if (!valid_map(manifest.records, manifest.count))
        return false;
    if (!engine.Initialize(config.local_controller, config.router_controller, SRNOS_SystemBootId(),
                           manifest.records, manifest.count))
        return false;
    for (unsigned bus = 1; bus <= 4; ++bus)
        if (remote_mask & (1u << (bus - 1)))
            SRNOS_CANRouterCoreSetBackend(uint8_t(0x80u + bus), &remote_ops);
    status.generation = 1;
    status.reset_count = 1;
    prepared = true;
    reset_remote();
    reset_stream();
    reset_packet();
    announce(SRNOS_CAN_LINK_EVENT_RESET_REQUIRED);
    publish();
    return true;
}
extern "C" bool SRNOS_CANLinkReceive(uint8_t controller, const Frame *frame, uint32_t now) {
    if (!prepared || config.role == SRNOS_CAN_LINK_DISABLED || controller != config.local_controller)
        return false;
    Guard g;
    if (!frame || frame->id != RouterId) {
        ++status.invalid_packets;
        return true;
    }
    const unsigned dlc = dlc_index(frame->length);
    if (dlc < 16)
        ++traffic.rx_dlc_frames[dlc];
    if (received.count == RxCapacity) {
        received.pop();
        ++status.rx_overflow;
    }
    (void)received.push({*frame, now, micros()});
    ++status.rx_packets;
    wake();
    return true;
}
extern "C" void SRNOS_CANLinkNoteTxComplete(uint8_t controller) {
    if (!prepared || config.role == SRNOS_CAN_LINK_DISABLED)
        return;
    Guard g;
    if (controller == config.local_controller) {
        if (inflight)
            --inflight;
    }
}
extern "C" bool SRNOS_CANLinkReadyForChannel(SRNOS_CANChannel ch) {
    Guard g;
    if (ch >= 0x81 && ch <= 0x84)
        return prepared && ready && (remote_mask & (1u << (ch - 0x81u)));
    return true;
}
extern "C" uint32_t SRNOS_CANLinkNextWait(uint8_t controller, uint32_t) {
    return prepared && config.role != SRNOS_CAN_LINK_DISABLED && controller == config.local_controller
               ? 1u
               : UINT32_MAX;
}
extern "C" void SRNOS_CANLinkService(uint8_t controller, uint32_t now) {
    if (!prepared || config.role == SRNOS_CAN_LINK_DISABLED || controller != config.local_controller)
        return;
    now = refresh(now);
    /* Discovery can last indefinitely with the cable disconnected. Native
     * retry must also run there, not only after a once-READY protocol fault. */
    {
        Guard g;
        (void)SRNOS_FDCANRetryRecovery(controller, now);
    }
    engine.Tick(now);
    if (engine.Ready() && !SRNOS_FDCANIsReady(controller))
        fault(Failure::BackendError);
    const auto diag = SRNOS_FDCANGetDiag(controller);
    if (diag.recovery_completed != recovery_completed) {
        recovery_completed = diag.recovery_completed;
        if (engine.Ready())
            fault(Failure::BackendError);
        /* Native recovery has aborted/cleared the hardware queues. Before
         * READY only idempotent control packets existed; release their credits
         * and let the frozen handshake retry. No business replay is allowed. */
        else {
            Guard g;
            inflight = 0;
        }
    }
    for (unsigned n = 0; n < RxCapacity; ++n) {
        Received rx{};
        {
            Guard g;
            if (!received.count)
                break;
            rx = received.front();
            received.pop();
        }
        now = refresh(now);
        if (!engine.OnFrame(rx.frame, now) && !measurement(rx, now) && !device_message(rx, now) &&
            !stream_receive(rx, now) && !packet_receive(rx, now))
            business(rx, now);
        engine.Tick(now);
        if (engine.GetState() == State::Fault) {
            clean_fault(now);
            break;
        }
        publish();
    }
    if (engine.GetState() == State::Fault)
        clean_fault(now);
    restart(now);
    if (status.time_synchronized && age_ms(now, time_valid_at) > 300)
        status.time_synchronized = false;
    expire_stream(now);
    expire_packet(now);
    publish();
    for (unsigned bus = 1; bus <= 4; ++bus)
        if (remote_mask & (1u << (bus - 1))) {
            const auto ch = uint8_t(0x80u + bus);
            if (ready)
                SRNOS_CANRouterCoreDrainTx(ch, now);
            else
                SRNOS_CANRouterCoreTickAdapters(ch, now);
        }
    for (unsigned n = 0; n < 2; ++n) {
        now = refresh(now);
        {
            Guard g;
            if (inflight >= 2)
                break;
        }
        /* ACTIVATE is the peer's permission to begin publishing inputs. Wait
         * for our local reset consumers first, so READY_ACK can open reception
         * immediately. Tick/RX/recovery above still progress every round;
         * the native worker retains its bounded 1 ms wait while ACK is pending. */
        if (engine.GetState() == State::Activate && status.consumer_pending)
            break;
        Frame frame{};
        if (engine.PollTx(frame, now)) {
            if (!push(frame))
                break;
        } else if (engine.Ready()) {
            if (transmit_measurement(now))
                continue;
            if (!ready)
                break;
            if (transmit_device(now))
                continue;
            if (transmit_business(now))
                continue;
            /* Protocol packets spend only residual hardware credits, at most
             * one fragment per ms. Control, measurements, motor and INS keep
             * their existing ordering/quota. Congestion expires a packet
             * instead of extending motor latency or closing the session. */
            if (!transmit_packet(now))
                break;
        } else
            break;
    }
    if (engine.GetState() == State::Fault)
        clean_fault(now);
    publish();
}
extern "C" bool SRNOS_CANLinkGetStatus(SRNOS_CANLinkStatus *out) {
    if (!out || !prepared)
        return false;
    Guard g;
    *out = status;
    return true;
}
extern "C" bool SRNOS_CANLinkBindStream(const SRNOS_CANLinkStreamBinding *binding) {
    if (prepared || stream_bound || SRNOS_CAN_ConfigurationFrozen() || !binding ||
        binding->kind != SRNOS_CAN_LINK_STREAM_ATTITUDE || binding->requested_period_ms > 10 ||
        (binding->requested_period_ms && !binding->receive))
        return false;
    stream_binding = *binding;
    stream_bound = true;
    return true;
}
extern "C" bool SRNOS_CANLinkGetStreamStatus(SRNOS_CANLinkStreamStatus *out) {
    if (!out || !prepared)
        return false;
    Guard g;
    *out = stream_status;
    return true;
}
extern "C" bool SRNOS_CANLinkGetTraffic(SRNOS_CANLinkTraffic *out) {
    if (!out || !prepared)
        return false;
    Guard g;
    *out = traffic;
    return true;
}
extern "C" bool SRNOS_CANLinkBindPacket(const SRNOS_CANLinkPacketBinding *binding) {
    if (prepared || packet_bound || SRNOS_CAN_ConfigurationFrozen() || !binding ||
        binding->kind != SRNOS_CAN_LINK_PACKET_VT03 || binding->flags != SRNOS_CAN_LINK_PACKET_DUPLEX)
        return false;
    if (SRNOS_CANLinkDeclaredConfig()->role != SRNOS_CAN_LINK_MASTER || binding->requested_port < 1 ||
        binding->requested_port > 5 || binding->requested_port == 3)
        return false;
    packet_binding = *binding;
    packet_bound = true;
    return true;
}
extern "C" SRNOS_CANLinkPacketResult SRNOS_CANLinkPacketWrite(const uint8_t *payload, uint16_t length) {
    if (!payload || !length || length > SRNOS_CAN_LINK_PACKET_MAX_BYTES)
        return SRNOS_CAN_LINK_PACKET_INVALID;
    Guard g;
    if (!packet_ready())
        return SRNOS_CAN_LINK_PACKET_NOT_READY;
    const uint32_t now = SRNOS_TimeMs();
    expire_packet(now);
    if (packet_tx.count == SRNOS_CAN_LINK_PACKET_QUEUE_DEPTH) {
        ++packet_status.tx_full;
        return SRNOS_CAN_LINK_PACKET_FULL;
    }
    /* Fill the uncommitted slot directly while guarded; avoid a 320-byte
     * temporary on the service worker stack. Publication is the final count. */
    Packet &packet = packet_tx.values[(packet_tx.head + packet_tx.count) % SRNOS_CAN_LINK_PACKET_QUEUE_DEPTH];
    packet.time = now;
    packet.length = length;
    packet.sequence = ++packet_tx_sequence;
    std::memcpy(packet.data, payload, length);
    ++packet_tx.count;
    packet_status.tx_depth = uint8_t(packet_tx.count);
    wake();
    return SRNOS_CAN_LINK_PACKET_OK;
}
extern "C" SRNOS_CANLinkPacketResult SRNOS_CANLinkPacketRead(uint8_t *payload, uint16_t capacity,
                                                             uint16_t *length,
                                                             SRNOS_CANLinkPacketContext *context) {
    if (!payload || !length || !context)
        return SRNOS_CAN_LINK_PACKET_INVALID;
    *length = 0;
    *context = {};
    Guard g;
    if (!packet_ready())
        return SRNOS_CAN_LINK_PACKET_NOT_READY;
    const uint32_t now = SRNOS_TimeMs();
    expire_packet(now);
    if (!packet_rx.count)
        return SRNOS_CAN_LINK_PACKET_EMPTY;
    const Packet &packet = packet_rx.front();
    if (capacity < packet.length)
        return SRNOS_CAN_LINK_PACKET_INVALID;
    std::memcpy(payload, packet.data, packet.length);
    *length = packet.length;
    context->session = engine.Session();
    context->generation = status.generation;
    context->age_ms = age_ms(now, packet.time);
    context->sequence = packet.sequence;
    context->port = packet_status.port;
    context->received_ms = now - context->age_ms;
    packet_rx.pop();
    packet_status.rx_depth = uint8_t(packet_rx.count);
    return SRNOS_CAN_LINK_PACKET_OK;
}
extern "C" bool SRNOS_CANLinkGetPacketStatus(SRNOS_CANLinkPacketStatus *out) {
    if (!out || !prepared)
        return false;
    Guard g;
    *out = packet_status;
    out->active = packet_ready();
    out->tx_depth = uint8_t(packet_tx.count);
    out->rx_depth = uint8_t(packet_rx.count);
    return true;
}
extern "C" SRNOS_CANLinkResult SRNOS_CANLinkSubscribe(SRNOS_CANLinkConsumer *out) {
    if (prepared || SRNOS_CAN_ConfigurationFrozen())
        return SRNOS_CAN_LINK_FROZEN;
    if (!out || consumer_count >= 8 || SRNOS_CANLinkDeclaredConfig()->role == SRNOS_CAN_LINK_DISABLED)
        return SRNOS_CAN_LINK_INVALID;
    *out = ++consumer_count;
    return SRNOS_CAN_LINK_OK;
}
extern "C" bool SRNOS_CANLinkPollEvent(SRNOS_CANLinkConsumer id, SRNOS_CANLinkEvent *out) {
    Guard g;
    if (!out || !prepared || !id || id > consumer_count)
        return false;
    auto &c = consumers[id - 1];
    if (c.acknowledged != status.generation) {
        *out = {status.generation, SRNOS_CAN_LINK_EVENT_RESET_REQUIRED, reset_reason, engine.Session(), 0, 0};
        return true;
    }
    for (unsigned i = 0; i < MaxRecords; ++i)
        if (c.device_pending & (UINT64_C(1) << i)) {
            const auto &d = devices[i];
            *out = {d.status.generation,
                    SRNOS_CAN_LINK_EVENT_DEVICE_RESET_REQUIRED,
                    SRNOS_CAN_LINK_FAILURE_BACKEND_ERROR,
                    engine.Session(),
                    d.status.channel,
                    d.status.entity};
            return true;
        }
    if (c.seen == event_serial)
        return false;
    c.seen = event_serial;
    *out = latest_event;
    return true;
}
extern "C" bool SRNOS_CANLinkAcknowledgeReset(SRNOS_CANLinkConsumer id, uint32_t generation) {
    Guard g;
    if (!prepared || !id || id > consumer_count || generation != status.generation)
        return false;
    consumers[id - 1].acknowledged = generation;
    consumers[id - 1].seen = event_serial;
    wake();
    return true;
}
extern "C" bool SRNOS_CANLinkGetDeviceStatus(uint8_t entity, SRNOS_CANLinkDeviceStatus *out) {
    Guard g;
    if (!out || !prepared || !engine.Ready() || !device_session || device_session != engine.Session() ||
        !entity || entity > MaxRecords || !devices[entity - 1u].declared)
        return false;
    *out = devices[entity - 1u].status;
    return true;
}
extern "C" bool SRNOS_CANLinkAcknowledgeDeviceReset(SRNOS_CANLinkConsumer id, uint8_t entity,
                                                    uint32_t generation, uint64_t session) {
    Guard g;
    if (!prepared || !ready || !id || id > consumer_count || !engine.Ready() || !device_session ||
        session != device_session || session != engine.Session() ||
        consumers[id - 1u].acknowledged != status.generation || !entity || entity > MaxRecords ||
        !devices[entity - 1u].declared || generation != devices[entity - 1u].status.generation ||
        !(consumers[id - 1u].device_pending & (UINT64_C(1) << (entity - 1u))))
        return false;
    consumers[id - 1u].device_pending &= ~(UINT64_C(1) << (entity - 1u));
    devices[entity - 1u].notify_at = SRNOS_TimeMs();
    wake();
    return true;
}
extern "C" bool SRNOS_CANLinkReadTrace(uint32_t *cursor, SRNOS_CANLinkTrace *out) {
    Guard g;
    if (!cursor || !out || *cursor == trace_sequence)
        return false;
    if (uint32_t(trace_sequence - *cursor) > 64)
        *cursor = trace_sequence - 64;
    *out = traces[*cursor % 64];
    ++*cursor;
    return true;
}

#else
static bool prepared;
extern "C" bool SRNOS_CANLinkPrepare(void) {
    if (prepared)
        return false;
    prepared = true;
    return true;
}
extern "C" bool SRNOS_CANLinkReadyForChannel(SRNOS_CANChannel channel) {
    return !SRNOS_CANChannelIsRemote(channel);
}
extern "C" void SRNOS_CANLinkService(uint8_t, uint32_t) {}
extern "C" uint32_t SRNOS_CANLinkNextWait(uint8_t, uint32_t) {
    return UINT32_MAX;
}
extern "C" bool SRNOS_CANLinkReceive(uint8_t, const SRNOS_CANFDFrame *, uint32_t) {
    return false;
}
extern "C" void SRNOS_CANLinkNoteTxComplete(uint8_t) {}
extern "C" bool SRNOS_CANLinkBindStream(const SRNOS_CANLinkStreamBinding *) {
    return false;
}
extern "C" bool SRNOS_CANLinkBindPacket(const SRNOS_CANLinkPacketBinding *) {
    return false;
}

extern "C" SRNOS_CANLinkPacketResult SRNOS_CANLinkPacketWrite(const uint8_t *, uint16_t) {
    return SRNOS_CAN_LINK_PACKET_NOT_READY;
}
extern "C" SRNOS_CANLinkPacketResult SRNOS_CANLinkPacketRead(uint8_t *, uint16_t, uint16_t *length,
                                                             SRNOS_CANLinkPacketContext *context) {
    if (length)
        *length = 0;
    if (context)
        *context = {};
    return SRNOS_CAN_LINK_PACKET_NOT_READY;
}
extern "C" SRNOS_CANLinkResult SRNOS_CANLinkSubscribe(SRNOS_CANLinkConsumer *) {
    return SRNOS_CAN_LINK_UNAVAILABLE;
}
extern "C" bool SRNOS_CANLinkPollEvent(SRNOS_CANLinkConsumer, SRNOS_CANLinkEvent *) {
    return false;
}
extern "C" bool SRNOS_CANLinkAcknowledgeReset(SRNOS_CANLinkConsumer, uint32_t) {
    return false;
}
extern "C" bool SRNOS_CANLinkAcknowledgeDeviceReset(SRNOS_CANLinkConsumer, uint8_t, uint32_t, uint64_t) {
    return false;
}
extern "C" bool SRNOS_CANLinkGetDeviceStatus(uint8_t, SRNOS_CANLinkDeviceStatus *) {
    return false;
}
extern "C" bool SRNOS_CANLinkReadTrace(uint32_t *, SRNOS_CANLinkTrace *) {
    return false;
}

template <class T> static bool copy_disabled_status(T *out) {
    if (!prepared || !out)
        return false;
    *out = {};
    return true;
}
extern "C" bool SRNOS_CANLinkGetStatus(SRNOS_CANLinkStatus *out) {
    return copy_disabled_status(out);
}
extern "C" bool SRNOS_CANLinkGetStreamStatus(SRNOS_CANLinkStreamStatus *out) {
    return copy_disabled_status(out);
}
extern "C" bool SRNOS_CANLinkGetPacketStatus(SRNOS_CANLinkPacketStatus *out) {
    return copy_disabled_status(out);
}
extern "C" bool SRNOS_CANLinkGetTraffic(SRNOS_CANLinkTraffic *out) {
    return copy_disabled_status(out);
}
#endif
