#include "router_link_internal.h"
#include "router_link_protocol.hpp"
#include "router_link_stream_internal.h"
#include "router_link_packet_internal.h"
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

namespace SRNOS::CAN::RouterLink::Detail {
/* All protocol state belongs to the reserved native TX worker. Other workers
 * only copy bounded records under the same interrupt mask. No extra task/heap. */
class Guard {
    uint32_t saved_;
public:
    Guard():saved_(__get_BASEPRI()) {
        __set_BASEPRI_MAX(configMAX_SYSCALL_INTERRUPT_PRIORITY);__DSB();__ISB();
    }
    ~Guard() { __DMB();__set_BASEPRI(saved_); }
    Guard(const Guard &)=delete;
    Guard &operator=(const Guard &)=delete;
};
constexpr unsigned RxCapacity=16, SampleCapacity=64, EventCapacity=8;
constexpr uint32_t SampleTtlMs=20, EventRetryMs=5, EventDeadlineMs=100;
struct Sample { uint32_t time, time_us, device_generation; uint16_t sequence; uint8_t record, data[8]; };
struct Received { Frame frame; uint32_t time, time_us; };
template<class T, unsigned N> struct Ring {
    T values[N]{}; unsigned head{}, count{};
    bool push(const T &v) { if(count==N)return false;values[(head+count)%N]=v;++count;return true; }
    T &front() { return values[head]; }
    void pop() { head=(head+1)%N;--count; }
    void clear() { head=count=0; }
};
static Engine engine;
static SRNOS_CANRouterLinkConfig config;
static SRNOS_CANRouterLinkStatus status;
static SRNOS_CANRouterLinkStreamBinding stream_binding;
static SRNOS_CANRouterLinkStreamStatus stream_status;
static SRNOS_CANRouterLinkTraffic traffic;
struct MeterBinding { uint16_t id; SRNOS_CANRouterLinkMeterRx receive; void *user; };
static MeterBinding meters[2];
static SRNOS_CANRouterLinkPacketBinding packet_binding;
static SRNOS_CANRouterLinkPacketStatus packet_status;
/* Each queue slot is 320 B on ARM. The active TX packet remains in its FIFO
 * until the last fragment is admitted; no second 309-byte TX copy is needed. */
struct Packet { uint32_t time; uint16_t length, sequence; uint8_t data[SRNOS_CAN_ROUTER_LINK_PACKET_MAX_BYTES]; };
static_assert(sizeof(Packet)==320, "Packet storage budget changed");
static_assert(sizeof(SRNOS_CANRouterLinkPacketStatus)==80, "Keep packet diagnostics bounded");
static Ring<Packet,SRNOS_CAN_ROUTER_LINK_PACKET_QUEUE_DEPTH> packet_tx, packet_rx;
static Packet packet_assembly;
static bool packet_bound, packet_rx_pending, packet_rx_seen;
static uint8_t packet_record, packet_tx_part, packet_rx_parts;
static uint16_t packet_tx_sequence, packet_rx_last;
static uint32_t packet_rx_started, packet_send_after;
constexpr size_t PacketFragmentBytes=47, PacketFragmentHeaderBytes=5;
constexpr uint32_t PacketAssemblyMs=20;
static bool stream_bound, stream_prefer=true, stream_tx_pending, stream_rx_pending, stream_rx_seen;
static uint8_t stream_tx_payload[SRNOS_CAN_ROUTER_LINK_STREAM_BYTES], stream_rx_payload[SRNOS_CAN_ROUTER_LINK_STREAM_BYTES];
static uint8_t stream_tx_part;
static uint8_t stream_rx_parts;
static uint16_t stream_tx_sequence, stream_rx_sequence, stream_rx_last;
static uint32_t stream_next, stream_tx_started, stream_rx_started;
constexpr uint32_t StreamDeadlineMs=5;
static Ring<Received,RxCapacity> received;
static Ring<Sample,SampleCapacity> samples;
static Ring<Sample,EventCapacity> events;
static uint16_t source_seq[MaxRecords], sink_seq[MaxRecords];
static bool sink_seen[MaxRecords];
static bool prepared, ready, fault_cleaned, stop_mode, transport_announced;
static uint32_t reconnect_at, stop_at, attempt_counter;
struct Consumer { uint32_t acknowledged, seen; uint64_t device_pending; };
static Consumer consumers[8];
static uint8_t consumer_count;
static uint32_t event_serial;
static SRNOS_CANRouterLinkEvent latest_event;
static SRNOS_CANRouterLinkFailure reset_reason;
static SRNOS_CANRouterLinkTrace traces[64];
static uint32_t trace_sequence;
struct Receipt { Sample sample; uint8_t stage; };
static Ring<Receipt,8> receipts;
static bool time_reply, time_waiting;
static uint16_t time_sequence, time_reply_sequence;
static uint32_t time_next, time_sent, time_t1, time_t2, time_valid_at;
static uint32_t command_at[MaxRecords];
static bool command_seen[MaxRecords];
static uint8_t downstream_mask, remote_mask;
static uint32_t inflight;
static uint32_t recovery_completed;
static uint16_t data_sequence, event_sequence, last_data_sequence, last_event_sequence;
static bool data_seen, event_seen, event_active, ack_pending;
static uint8_t last_event_record, ack_record;
static uint16_t ack_sequence;
static uint32_t event_started, event_next;
static Sample active_event;
static Sample last_event;
static bool ack_rejected, last_event_rejected;
struct Device {
    SRNOS_CANRouterLinkDeviceStatus status;
    bool declared, blocked, peer_ack, notice, request, ack_ready, stop_pending;
    uint32_t notify_at;
};
static Device devices[MaxRecords];
static uint64_t device_session;
static uint8_t source_adapter[MaxRecords];
static uint8_t command_payload[MaxRecords][8];
struct Downstream {
    bool blocked, pending_seen, probing;
    uint8_t next_stop;
    uint32_t pending_since, completed, token, probe_started, retry_at;
};
static Downstream downstream[4];
static uint32_t downstream_completed[4];
static uint8_t device_notice_cursor, device_limit;

static uint16_t get16(const uint8_t *p) { uint16_t v{};(void)SRNOS_Endian_LoadLE16(SRNOS_Memory_Bytes(p,2),0,&v);return v; }
static void put16(uint8_t *p,uint16_t v) { (void)SRNOS_Endian_StoreLE16(SRNOS_Memory_MutableBytes(p,2),0,v); }
static uint32_t get32(const uint8_t *p) { uint32_t v{};(void)SRNOS_Endian_LoadLE32(SRNOS_Memory_Bytes(p,4),0,&v);return v; }
static void put32(uint8_t *p,uint32_t v) { (void)SRNOS_Endian_StoreLE32(SRNOS_Memory_MutableBytes(p,4),0,v); }
static uint32_t micros() { return uint32_t(SRNOS_TimeUs()); }
static bool newer(uint16_t a,uint16_t b) { return int16_t(a-b)>0; }
static bool elapsed(uint32_t now,uint32_t deadline) { return int32_t(now-deadline)>=0; }
static uint32_t refresh(uint32_t now) { const uint32_t current=SRNOS_TimeMs();return int32_t(current-now)>0?current:now; }
static uint32_t age_ms(uint32_t now,uint32_t then) { return int32_t(now-then)>0?now-then:0; }
static bool can_record(const Record &r) { return r.kind==RecordKind::Business || r.kind==RecordKind::Stop; }
static void wake() { SRNOS_NativeCANBackendSignalTx(config.local_controller); }
static void initialize_devices();
static bool device_open(uint8_t entity);
static void isolate_device(uint8_t entity, SRNOS_CANRouterLinkDeviceReason reason, uint32_t now);
static void isolate_bus(uint8_t bus, uint32_t now);
static void maintain_downstream(uint32_t now);
static bool device_message(const Received &rx,const Header &h,uint32_t now);
static bool transmit_device(uint32_t now);
static bool compose_group(uint8_t channel, uint32_t id, uint8_t flags, SRNOS_CANFrame &frame);
static bool tail_zero(const Frame &f,size_t end);
static unsigned dlc_index(uint8_t length) {
    constexpr uint8_t lengths[]={0,1,2,3,4,5,6,7,8,12,16,20,24,32,48,64};
    for(unsigned i=0;i<16;++i)if(lengths[i]==length)return i;
    return 16;
}
static uint32_t stream_crc(const uint8_t *bytes) {
    return SRNOS_CRC32Update(SRNOS_CRC32_INIT,bytes,SRNOS_CAN_ROUTER_LINK_STREAM_BYTES)^SRNOS_CRC32_FINAL_XOR;
}
static void reset_stream() {
    if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
        stream_tx_pending=false;stream_tx_part=0;stream_tx_sequence=0;
        stream_next=SRNOS_TimeMs();stream_prefer=true;
    } else {
        stream_rx_pending=stream_rx_seen=false;stream_rx_parts=0;
        stream_rx_sequence=stream_rx_last=0;
    }
    stream_status.active=false;
    if(stream_bound && stream_binding.reset)stream_binding.reset(status.generation);
}
static bool packet_ready() {
    return prepared && packet_bound && packet_record && ready && engine.Ready() &&
           packet_status.session==engine.Session() && packet_status.generation==status.generation;
}
static void reset_packet() {
    Guard g;
    const uint32_t count=packet_tx.count+packet_rx.count+(packet_rx_pending?1u:0u);
    packet_status.reset_dropped+=count;packet_status.dropped+=count;
    packet_tx.clear();packet_rx.clear();packet_rx_pending=packet_rx_seen=false;
    packet_tx_part=packet_rx_parts=0;packet_tx_sequence=packet_rx_last=0;
    packet_status.tx_depth=packet_status.rx_depth=0;packet_status.active=false;
    packet_send_after=SRNOS_TimeMs();
}
static void retire_packet_rx() {
    packet_rx_last=packet_assembly.sequence;packet_rx_seen=true;
    packet_rx_pending=false;packet_rx_parts=0;
}
/* All packet mutation is bounded by one interrupt guard. Neither this path
 * nor reassembly invokes service/application callbacks in the CAN worker. */
static void expire_packet(uint32_t now) {
    Guard g;
    while(packet_tx.count && age_ms(now,packet_tx.front().time)>=SRNOS_CAN_ROUTER_LINK_PACKET_MAX_AGE_MS) {
        packet_tx.pop();packet_tx_part=0;++packet_status.expired;++packet_status.dropped;
    }
    while(packet_rx.count && age_ms(now,packet_rx.front().time)>=SRNOS_CAN_ROUTER_LINK_PACKET_MAX_AGE_MS) {
        packet_rx.pop();++packet_status.expired;++packet_status.dropped;
    }
    if(packet_rx_pending) {
        if(age_ms(now,packet_assembly.time)>=SRNOS_CAN_ROUTER_LINK_PACKET_MAX_AGE_MS) {
            retire_packet_rx();++packet_status.expired;++packet_status.dropped;
        } else if(age_ms(now,packet_rx_started)>=PacketAssemblyMs) {
            retire_packet_rx();++packet_status.partial_timeouts;++packet_status.dropped;
        }
    }
    packet_status.tx_depth=uint8_t(packet_tx.count);packet_status.rx_depth=uint8_t(packet_rx.count);
}
static bool same_frame(const SRNOS_CANFrame &a,const SRNOS_CANFrame &b) {
    return a.id==b.id && a.flags==b.flags && a.dlc==b.dlc && !std::memcmp(a.data,b.data,a.dlc);
}
static void trace(uint8_t stage,const Sample &s,int32_t delay=0,uint32_t uncertainty=0) {
    Guard g;const Record &r=engine.Records()[s.record];
    auto &t=traces[trace_sequence%64];t={};t.sequence=++trace_sequence;
    t.local_time_us=s.time_us;t.generation=status.generation;t.can_id=r.kind==RecordKind::Stop?r.stop.id:r.route.id;
    t.delay_us=delay;t.uncertainty_us=uncertainty;t.source_sequence=s.sequence;
    t.stage=stage;t.channel=r.channel;t.length=r.kind==RecordKind::Stop?r.stop.dlc:r.route.length;t.record_tag=s.record+1;
    std::memcpy(t.data,s.data,t.length);
}
static void announce(SRNOS_CANRouterLinkEventKind kind) {
    Guard g;latest_event={status.generation,kind,reset_reason,engine.Session(),0,0};++event_serial;
}
static void reset_remote() {
    for(unsigned bus=1;bus<=4;++bus)if(remote_mask&(1u<<(bus-1)))
        SRNOS_CANRouterCoreResetRemote(uint8_t(0x80u+bus));
}
static bool matches(const SRNOS_CANRouteDescriptor &r,const SRNOS_CANFrame &f) {
    return r.id==f.id && r.flags==f.flags && r.length==f.dlc &&
        (!r.match_mask || (f.data[r.match_offset]&r.match_mask)==r.match_value);
}
static bool group_payload_valid(const Record &r,const uint8_t *data) {
    if(r.route.group_slot==SRNOS_CAN_ROUTE_RAW_SLOT)return true;
    uint8_t slots=0;
    for(size_t i=0;i<engine.RecordCount();++i) {
        const Record &other=engine.Records()[i];
        if(other.kind==RecordKind::Business && other.channel==r.channel && other.route.direction==SRNOS_CAN_ROUTE_TX &&
           other.route.id==r.route.id && other.route.flags==r.route.flags && other.route.group_slot<4)
            slots|=uint8_t(1u<<other.route.group_slot);
    }
    for(unsigned slot=0;slot<4;++slot)
        if(!(slots&(1u<<slot)) && (data[2*slot] || data[2*slot+1]))return false;
    return true;
}
static bool predicates_overlap(const SRNOS_CANRouteDescriptor &a,const SRNOS_CANRouteDescriptor &b) {
    return !a.match_mask || !b.match_mask || a.match_offset!=b.match_offset ||
        !((a.match_value^b.match_value)&a.match_mask&b.match_mask);
}
static bool valid_map(const Record *records,size_t count,void *) {
    bool have_stream=false,have_packet=false;
    for(size_t i=0;i<count;++i) {
        const Record &a=records[i];
        if(a.kind==RecordKind::Packet) {
            if(have_packet || !packet_bound || a.channel || !a.entity ||
               a.packet.kind!=packet_binding.kind || a.packet.port<1 || a.packet.port>5 ||
               (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER?
                    !(packet_binding.available_port_mask&(1u<<(a.packet.port-1u))):
                    a.packet.port!=packet_binding.requested_port) || a.packet.flags!=packet_binding.flags)return false;
            for(size_t j=0;j<count;++j)if(j!=i && records[j].entity==a.entity)return false;
            have_packet=true;continue;
        }
        if(a.kind==RecordKind::Stream) {
            if(have_stream || !stream_bound || a.channel || !a.entity || a.stream.kind!=stream_binding.kind ||
               !a.stream.period_ms || a.stream.period_ms>10 ||
               (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER?!stream_binding.available:
                 stream_binding.requested_period_ms!=a.stream.period_ms))return false;
            for(size_t j=0;j<count;++j)if(j!=i && records[j].entity==a.entity)return false;
            have_stream=true;continue;
        }
        const auto *c=SRNOS_CANControllerConfigOf(a.channel);
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER &&
           (!c || c->mode!=SRNOS_CAN_MODE_CLASSIC || c->nominal_bitrate!=1000000 ||
            a.channel==config.local_controller || SRNOS_CANRouterCoreHasRegistrations(a.channel)))return false;
        bool paired=false;
        for(size_t j=0;j<count;++j) {
            const Record &b=records[j];
            if(!can_record(b))continue;
            if(a.channel!=b.channel || a.entity!=b.entity || a.kind==b.kind)continue;
            const Record &tx=a.kind==RecordKind::Business?a:b;
            const Record &stop=a.kind==RecordKind::Stop?a:b;
            if(tx.route.direction!=SRNOS_CAN_ROUTE_TX)continue;
            if(tx.route.id!=stop.stop.id || tx.route.flags!=stop.stop.flags)return false;
            if(tx.route.group_slot!=SRNOS_CAN_ROUTE_RAW_SLOT)
                for(unsigned k=0;k<stop.stop.dlc;++k)if(stop.stop.data[k])return false;
            /* DM velocity commands are 4 B while its disable/event is 8 B.
             * Every TX entity needs STOP; STOP itself must match at least one
             * TX envelope, not necessarily every periodic payload length. */
            if(a.kind==RecordKind::Business || tx.route.length==stop.stop.dlc)paired=true;
        }
        if((a.kind==RecordKind::Stop || a.route.direction==SRNOS_CAN_ROUTE_TX) && !paired)return false;
        for(size_t j=0;j<i;++j) {
            const Record &b=records[j];
            if(a.entity==b.entity && a.channel!=b.channel)return false;
            if(!can_record(b))continue;
            if(a.kind==RecordKind::Stop || b.kind==RecordKind::Stop) {
                if(a.kind==b.kind && a.entity==b.entity)return false;
                continue;
            }
            if(a.channel!=b.channel || a.route.id!=b.route.id || a.route.flags!=b.route.flags ||
               a.route.direction!=b.route.direction)continue;
            if(a.route.direction==SRNOS_CAN_ROUTE_RX) {
                if(a.route.length==b.route.length && predicates_overlap(a.route,b.route))return false;
            } else if(a.route.group_slot!=SRNOS_CAN_ROUTE_RAW_SLOT || b.route.group_slot!=SRNOS_CAN_ROUTE_RAW_SLOT) {
                if(a.route.group_slot==SRNOS_CAN_ROUTE_RAW_SLOT || b.route.group_slot==SRNOS_CAN_ROUTE_RAW_SLOT ||
                   a.route.group_slot==b.route.group_slot)return false;
            } else if(a.entity!=b.entity || a.route.delivery==b.route.delivery)return false;
        }
    }
    return true;
}
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
struct Manifest { Record records[MaxRecords]; size_t count; uint8_t next_entity, channels[4][SRNOS_CAN_REMOTE_MAX_ADAPTERS]; };
static bool describe(SRNOS_CANChannel ch,uint8_t adapter,const SRNOS_CANRouteDescriptor *route,void *user) {
    auto &m=*static_cast<Manifest *>(user);const unsigned bus=unsigned(ch)-0x81u;
    if(bus>=4 || adapter>=SRNOS_CAN_REMOTE_MAX_ADAPTERS || m.count==MaxRecords)return false;
    uint8_t &entity=m.channels[bus][adapter];if(!entity)entity=++m.next_entity;
    source_adapter[entity-1u]=adapter;
    auto &r=m.records[m.count++];r.channel=uint8_t(bus+1);r.entity=entity;r.kind=RecordKind::Business;r.route=*route;
    remote_mask|=uint8_t(1u<<bus);return true;
}
static bool describe_stop(SRNOS_CANChannel ch,uint8_t adapter,const SRNOS_CANFrame *frame,void *user) {
    auto &m=*static_cast<Manifest *>(user);const unsigned bus=unsigned(ch)-0x81u;
    if(bus>=4 || adapter>=SRNOS_CAN_REMOTE_MAX_ADAPTERS || m.count==MaxRecords || !m.channels[bus][adapter])return false;
    auto &r=m.records[m.count++];r.channel=uint8_t(bus+1);r.entity=m.channels[bus][adapter];r.kind=RecordKind::Stop;r.stop=*frame;return true;
}
static bool remote_start(SRNOS_CANChannel) { return true; }
static uint8_t remote_free(SRNOS_CANChannel) {
    Guard g;return ready?uint8_t(SampleCapacity-samples.count):0;
}
static bool remote_push(SRNOS_CANChannel ch,const SRNOS_CANFrame *frame,SRNOS_CANRouterTxClass cls) {
    if(!frame)return false;
    Guard g;if(!ready)return false;
    const Record *rs=engine.Records();int index=-1;
    const uint8_t delivery=cls==SRNOS_CAN_ROUTER_TX_CLASS_URGENT?SRNOS_CAN_ROUTE_EVENT:SRNOS_CAN_ROUTE_PERIODIC;
    for(size_t i=0;i<engine.RecordCount();++i)
        if(rs[i].kind==RecordKind::Business && rs[i].channel==ch-0x80u && rs[i].route.direction==SRNOS_CAN_ROUTE_TX &&
           rs[i].route.delivery==delivery && matches(rs[i].route,*frame)){index=int(i);break;}
    /* Raw DJI one-shots still use its declared periodic group envelope. */
    if(index<0 && delivery==SRNOS_CAN_ROUTE_EVENT)
        for(size_t i=0;i<engine.RecordCount();++i)
            if(rs[i].kind==RecordKind::Business && rs[i].channel==ch-0x80u && rs[i].route.direction==SRNOS_CAN_ROUTE_TX &&
               rs[i].route.delivery==SRNOS_CAN_ROUTE_PERIODIC && matches(rs[i].route,*frame)){index=int(i);break;}
    if(index<0 || !group_payload_valid(rs[index],frame->data))return false;
    /* A grouped native frame is only packaging: each declared slot has its
     * own source sequence, lease and reset generation on the link. */
    Sample batch[4]{};unsigned count=0;
    for(size_t i=size_t(index);i<engine.RecordCount();++i) {
        const auto &r=rs[i];
        if(r.kind!=RecordKind::Business || r.channel!=ch-0x80u || r.route.direction!=SRNOS_CAN_ROUTE_TX ||
           !matches(r.route,*frame) || r.route.delivery!=rs[index].route.delivery)continue;
        if(i!=size_t(index) && (rs[index].route.group_slot==SRNOS_CAN_ROUTE_RAW_SLOT ||
                              r.route.group_slot==SRNOS_CAN_ROUTE_RAW_SLOT))continue;
        if(!device_open(r.entity))continue;
        if(count==4)return false;
        auto &s=batch[count++];s.record=uint8_t(i);s.time=SRNOS_TimeMs();s.time_us=micros();
        s.sequence=uint16_t(source_seq[i]+1u);s.device_generation=devices[r.entity-1u].status.generation;
        if(r.route.group_slot<4)std::memcpy(s.data+2u*r.route.group_slot,frame->data+2u*r.route.group_slot,2);
        else std::memcpy(s.data,frame->data,frame->dlc);
    }
    const bool event=rs[index].route.delivery==SRNOS_CAN_ROUTE_EVENT;
    if(count>(event?EventCapacity-events.count:SampleCapacity-samples.count))return false;
    for(unsigned i=0;i<count;++i) {
        const auto &s=batch[i];if(event)(void)events.push(s);else (void)samples.push(s);
        source_seq[s.record]=s.sequence;trace(SRNOS_CAN_ROUTER_LINK_TRACE_MASTER_COMMAND,s);
    }
    /* Do not wake the current link worker. Its transmit pass follows this
     * drain, and TX completion wakes it for backlog. An isolated device
     * must not hold up another adapter's poll/commit. */
    return true;
}
static void remote_signal(SRNOS_CANChannel) { wake(); }
static const SRNOS_CANRouterBackendOps remote_ops={remote_start,remote_free,remote_push,remote_signal,SRNOS_TimeMs,nullptr};

#endif
static bool push(const Frame &frame) {
    Guard g;if(inflight>=2 || !SRNOS_FDCANIsReady(config.local_controller))return false;
    if(frame.data[1]>=uint8_t(Type::Data) && frame.data[1]<=uint8_t(Type::EventAck) && !ready)return false;
    if((frame.data[1]==uint8_t(Type::StreamFirst) || frame.data[1]==uint8_t(Type::StreamSecond)) && !ready)return false;
    if(frame.data[1]==uint8_t(Type::Packet) && !packet_ready())return false;
    if(!SRNOS_FDCANTxPushFD(config.local_controller,&frame))return false;
    ++inflight;++status.tx_packets;
    const unsigned dlc=dlc_index(frame.length);if(dlc<16)++traffic.tx_dlc_frames[dlc];return true;
}
static void fault(Failure why) { Guard g;ready=false;engine.ForceFault(why); }
#include "router_link_isolation_internal.h"
static void clean_fault(uint32_t now) {
    { Guard g;ready=false;if(fault_cleaned)return;fault_cleaned=true;
      device_session=0;
      for(auto &consumer:consumers)consumer.device_pending=0;
      stop_mode=false;transport_announced=false;samples.clear();received.clear();
      if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER)events.clear();else receipts.clear();
      event_active=false;ack_pending=false;time_waiting=time_reply=false;status.time_synchronized=false;
      ++status.generation;++status.reset_count;reset_reason=static_cast<SRNOS_CANRouterLinkFailure>(engine.GetFailure());
      reconnect_at=now+50;stop_at=now; }
    for(unsigned bus=1;bus<=4;++bus) {
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && (remote_mask&(1u<<(bus-1))))
            SRNOS_CANRouterCoreResetRemote(SRNOS_CANChannel(0x80u+bus));
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && (downstream_mask&(1u<<(bus-1)))) {
            isolate_bus(uint8_t(bus),now);
            SRNOS_CANRouterCoreClearQueued(uint8_t(bus));
            if(bus<=3)SRNOS_FDCANAbortPending(uint8_t(bus));
        }
    }
    SRNOS_FDCANAbortPending(config.local_controller);
    reset_stream();
    reset_packet();
    { Guard g;stop_mode=BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER; }
    announce(SRNOS_CAN_ROUTER_LINK_EVENT_RESET_REQUIRED);
}
static void publish() {
    Guard g;
    /* MASTER owns a frozen manifest from startup. ROUTER exposes it only
     * after COMMIT and rejects changes even across reconnects. */
    if(!status.record_count && engine.RecordCount()) {
        for(size_t i=0;i<engine.RecordCount();++i) {
            const auto &r=engine.Records()[i];
            if(can_record(r)) {
                if(r.entity>device_limit && r.entity<=MaxRecords)device_limit=r.entity;
                if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER)downstream_mask|=uint8_t(1u<<(r.channel-1));
            } else if(r.kind==RecordKind::Stream)stream_status.period_ms=r.stream.period_ms;
            else if(r.kind==RecordKind::Packet) {
                packet_record=uint8_t(i+1);packet_status.kind=r.packet.kind;packet_status.port=r.packet.port;
            }
        }
        status.record_count=uint32_t(engine.RecordCount());
    }
    if(engine.Ready())initialize_devices();
    status.consumer_pending=0;
    for(unsigned i=0;i<consumer_count;++i)if(consumers[i].acknowledged!=status.generation)++status.consumer_pending;
    if(engine.Ready() && !fault_cleaned) {
        if(!transport_announced){transport_announced=true;announce(SRNOS_CAN_ROUTER_LINK_EVENT_TRANSPORT_READY);}
        if(!ready && (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER || !status.consumer_pending)) {
            /* A setter may have run while the consumer was resetting. Clear
             * all cached output again immediately before opening the gate. */
            if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER)reset_remote();
            ready=true;stop_mode=false;announce(SRNOS_CAN_ROUTER_LINK_EVENT_BUSINESS_READY);
        }
    } else ready=false;
    status.business_ready=ready;status.state=static_cast<SRNOS_CANRouterLinkState>(engine.GetState());
    status.failure=static_cast<SRNOS_CANRouterLinkFailure>(engine.GetFailure());status.session=engine.Session();
    status.map_hash=engine.MapHash();
    status.tx_inflight=inflight;status.sample_depth=samples.count;status.rx_depth=received.count;
    stream_status.session=engine.Session();stream_status.generation=status.generation;
    stream_status.active=ready && stream_status.period_ms!=0;
    packet_status.session=engine.Session();packet_status.generation=status.generation;
    packet_status.active=packet_ready();
    packet_status.tx_depth=uint8_t(packet_tx.count);packet_status.rx_depth=uint8_t(packet_rx.count);
}
static void stop_outputs(uint32_t now) {
    if(BuildRole!=SRNOS_CAN_ROUTER_LINK_ROUTER || !stop_mode || !elapsed(now,stop_at))return;
    stop_at=now+20;
    for(size_t i=0;i<engine.RecordCount();++i) {
        const Record &r=engine.Records()[i];if(r.kind!=RecordKind::Stop)continue;
        if(downstream[r.channel-1u].blocked)continue;
        bool duplicate=false;
        for(size_t j=0;j<i;++j) {
            const Record &b=engine.Records()[j];
            if(b.kind==RecordKind::Stop && b.channel==r.channel && same_frame(b.stop,r.stop))duplicate=true;
        }
        if(duplicate)continue;
        if(!SRNOS_CANRouterCorePostForwarded(r.channel,&r.stop,20)) {
            ++status.stop_frames;Sample s{};s.record=uint8_t(i);s.time=now;s.time_us=micros();
            std::memcpy(s.data,r.stop.data,r.stop.dlc);trace(SRNOS_CAN_ROUTER_LINK_TRACE_STOP,s);
        }
    }
}
static void restart(uint32_t now) {
    if(!fault_cleaned || !engine.CanRestart())return;
    /* Downstream cancellation is isolated by its own closed admission gate.
     * It must not prevent this transport, VT/INS or another bus reconnecting. */
    if(!elapsed(now,reconnect_at) || !SRNOS_FDCANIsReady(config.local_controller) || SRNOS_FDCANHasPending(config.local_controller))return;
    Guard g;
    /* Cancellation completion has no TX event. Reset credits only once the
     * hardware reports no pending request, never merely on abort request. */
    inflight=0;received.clear();samples.clear();
    if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER)events.clear();else receipts.clear();
    std::memset(source_seq,0,sizeof(source_seq));std::memset(sink_seen,0,sizeof(sink_seen));
    if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
        std::memset(command_seen,0,sizeof(command_seen));std::memset(command_payload,0,sizeof(command_payload));
    }
    active_event={};last_event={};ack_rejected=last_event_rejected=false;data_seen=event_seen=false;
    data_sequence=event_sequence=0;time_next=now;time_waiting=time_reply=false;
    uint64_t token=engine.BootId()+UINT64_C(0x9e3779b97f4a7c15)*(++attempt_counter);
    if(!token)token=++attempt_counter;
    if(engine.Restart(token,now)){fault_cleaned=false;++status.reconnect_count;}
}
static bool tail_zero(const Frame &f,size_t end) {
    for(size_t i=end;i<f.length;++i)if(f.data[i])return false;return true;
}
static void queue_receipt(const Sample &s,uint8_t stage) {
    if((s.sequence&15u)!=1u)return;
    if(!receipts.push({s,stage})){receipts.pop();(void)receipts.push({s,stage});}
}
static bool measurement(const Received &rx,const Header &h,uint32_t now) {
    if(h.type!=Type::TimeRequest && h.type!=Type::TimeResponse && h.type!=Type::AppliedReceipt)return false;
    if(!engine.Ready() || h.session!=engine.Session()){++status.session_rejects;return true;}
    const auto &f=rx.frame;
    if(h.type==Type::TimeRequest && BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && f.length>=16 && tail_zero(f,16)) {
        time_reply=true;time_reply_sequence=h.sequence;time_t1=get32(f.data+12);time_t2=rx.time_us;return true;
    }
    if(h.type==Type::TimeResponse && BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && f.length>=24 && tail_zero(f,24)) {
        if(!time_waiting || h.sequence!=time_sequence || get32(f.data+12)!=time_sent)return true;
        time_waiting=false;
        const uint32_t t2=get32(f.data+16),t3=get32(f.data+20);
        const int64_t rtt=int64_t(int32_t(rx.time_us-time_sent))-int32_t(t3-t2);
        if(rtt<0 || rtt>20000)return true;
        /* Modular midpoint also works when the board offset straddles the
         * signed half-cycle boundary; averaging two signed deltas does not. */
        const int32_t offset=int32_t(uint32_t(t2-time_sent)-uint32_t(rtt/2));
        /* Replace the estimate each exchange; uncertainty includes software
         * timestamp placement. Never extrapolate an old best RTT indefinitely. */
        status.remote_clock_offset_us=offset;status.time_rtt_us=uint32_t(rtt);
        status.time_uncertainty_us=uint32_t((rtt+1)/2)+10u;
        status.time_synchronized=true;time_valid_at=now;return true;
    }
    if(h.type==Type::AppliedReceipt && BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && f.length>=28 && tail_zero(f,28)) {
        if(!status.time_synchronized || age_ms(now,time_valid_at)>300)return true;
        const uint8_t tag=f.data[12],stage=f.data[13];const uint16_t seq=get16(f.data+14);
        if(!tag || tag>engine.RecordCount() || (stage!=SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND && stage!=SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_FEEDBACK))return true;
        const auto &r=engine.Records()[tag-1];if(r.kind!=RecordKind::Business)return true;
        const uint8_t wanted=stage==SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND?SRNOS_CAN_ROUTER_LINK_TRACE_MASTER_COMMAND:SRNOS_CAN_ROUTER_LINK_TRACE_MASTER_FEEDBACK;
        const uint8_t measured=stage==SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND?SRNOS_CAN_ROUTER_LINK_TRACE_COMMAND_DELAY:SRNOS_CAN_ROUTER_LINK_TRACE_FEEDBACK_DELAY;
        for(unsigned i=0;i<64 && i<trace_sequence;++i) {
            const auto &t=traces[(trace_sequence-1-i)%64];
            if(t.generation==status.generation && t.stage==measured && t.record_tag==tag && t.source_sequence==seq &&
               !std::memcmp(t.data,f.data+20,r.route.length))return true;
            if(t.generation!=status.generation || t.stage!=wanted || t.record_tag!=tag || t.source_sequence!=seq || std::memcmp(t.data,f.data+20,r.route.length))continue;
            const uint32_t remote=get32(f.data+16),translated=t.local_time_us+uint32_t(status.remote_clock_offset_us);
            const int32_t delay=stage==SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND?int32_t(remote-translated):int32_t(translated-remote);
            Sample s{};s.record=tag-1;s.sequence=seq;s.time_us=t.local_time_us;std::memcpy(s.data,t.data,r.route.length);
            trace(stage==SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND?SRNOS_CAN_ROUTER_LINK_TRACE_COMMAND_DELAY:SRNOS_CAN_ROUTER_LINK_TRACE_FEEDBACK_DELAY,
                  s,delay,status.time_uncertainty_us+age_ms(now,time_valid_at));
            break;
        }
        return true;
    }
    ++status.invalid_packets;return true;
}
static bool transmit_measurement(uint32_t now) {
    Frame frame{};uint8_t body[16]{};
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && time_reply) {
        put32(body,time_t1);put32(body+4,time_t2);put32(body+8,micros());
        EncodeFrame(BuildRole,Type::TimeResponse,time_reply_sequence,engine.Session(),body,12,frame);
        if(!push(frame))return false;time_reply=false;return true;
    }
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && elapsed(now,time_next)) {
        const uint32_t stamp=micros();put32(body,stamp);
        EncodeFrame(BuildRole,Type::TimeRequest,uint16_t(time_sequence+1),engine.Session(),body,4,frame);
        if(!push(frame))return false;++time_sequence;time_sent=stamp;time_waiting=true;time_next=now+100;return true;
    }
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && receipts.count) {
        const auto &r=receipts.front();body[0]=r.sample.record+1;body[1]=r.stage;put16(body+2,r.sample.sequence);
        put32(body+4,r.sample.time_us);std::memcpy(body+8,r.sample.data,8);
        EncodeFrame(BuildRole,Type::AppliedReceipt,0,engine.Session(),body,16,frame);
        if(!push(frame))return false;receipts.pop();return true;
    }
    return false;
}
static void expire_stream(uint32_t now) {
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && stream_rx_pending && age_ms(now,stream_rx_started)>=StreamDeadlineMs) {
        stream_rx_last=stream_rx_sequence;stream_rx_seen=true;stream_rx_pending=false;stream_rx_parts=0;
        ++stream_status.partial_timeouts;++stream_status.dropped;
    }
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && stream_tx_pending && age_ms(now,stream_tx_started)>=StreamDeadlineMs) {
        stream_tx_pending=false;stream_tx_part=0;++stream_status.dropped;
    }
}
static bool stream_receive(const Received &rx,const Header &h,uint32_t now) {
    if(h.type!=Type::StreamFirst && h.type!=Type::StreamSecond)return false;
    if(!ready || h.session!=engine.Session()){++status.session_rejects;return true;}
    if(BuildRole!=SRNOS_CAN_ROUTER_LINK_MASTER || !stream_status.active || !stream_binding.receive || rx.frame.length!=64) {
        ++stream_status.invalid;return true;
    }
    ++stream_status.rx_frames;
    expire_stream(now);
    if(age_ms(now,rx.time)>=StreamDeadlineMs){++stream_status.dropped;return true;}
    if(stream_rx_seen && !newer(h.sequence,stream_rx_last))return true;
    if(!stream_rx_pending || h.sequence!=stream_rx_sequence) {
        if(stream_rx_pending) {
            if(!newer(h.sequence,stream_rx_sequence))return true;
            ++stream_status.dropped;
        }
        stream_rx_pending=true;stream_rx_sequence=h.sequence;stream_rx_started=rx.time;stream_rx_parts=0;
    }
    const uint8_t bit=h.type==Type::StreamFirst?1u:2u;
    const size_t offset=bit==1?0:52;
    if(stream_rx_parts&bit) {
        if(std::memcmp(stream_rx_payload+offset,rx.frame.data+HeaderBytes,52)) {
            ++stream_status.invalid;++stream_status.dropped;
            stream_rx_pending=false;stream_rx_parts=0;stream_rx_seen=true;stream_rx_last=h.sequence;
        }
        return true;
    }
    std::memcpy(stream_rx_payload+offset,rx.frame.data+HeaderBytes,52);stream_rx_parts|=bit;
    if(stream_rx_parts!=3)return true;
    stream_rx_pending=false;stream_rx_parts=0;stream_rx_seen=true;stream_rx_last=h.sequence;
    SRNOS_CANRouterLinkStreamContext context{};
    context.session=engine.Session();context.generation=status.generation;context.received_us=SRNOS_TimeUs();
    context.clock_synchronized=status.time_synchronized && age_ms(now,time_valid_at)<=300;
    context.remote_clock_offset_us=status.remote_clock_offset_us;
    context.uncertainty_us=status.time_uncertainty_us+age_ms(now,time_valid_at);
    context.payload_crc=stream_crc(stream_rx_payload);
    stream_binding.receive(stream_rx_payload,&context);
    Guard g;++stream_status.rx_samples;stream_status.rx_token=h.sequence;stream_status.rx_crc=context.payload_crc;
    return true;
}
static bool transmit_stream(uint32_t now) {
    if(BuildRole!=SRNOS_CAN_ROUTER_LINK_ROUTER || !stream_status.active || !stream_binding.capture)return false;
    expire_stream(now);
    if(!stream_tx_pending) {
        if(!elapsed(now,stream_next))return false;
        stream_next=now+stream_status.period_ms;
        if(!stream_binding.capture(stream_tx_payload)){++stream_status.dropped;return false;}
        ++stream_tx_sequence;stream_tx_pending=true;stream_tx_part=0;stream_tx_started=now;
    }
    Frame frame{};
    EncodeFrame(BuildRole,stream_tx_part?Type::StreamSecond:Type::StreamFirst,stream_tx_sequence,
                engine.Session(),stream_tx_payload+52u*stream_tx_part,52,frame);
    if(!push(frame))return false;
    Guard g;++stream_status.tx_frames;
    if(stream_tx_part) {
        stream_tx_pending=false;stream_tx_part=0;++stream_status.tx_samples;
        stream_status.tx_token=stream_tx_sequence;stream_status.tx_crc=stream_crc(stream_tx_payload);
        stream_prefer=false;
    } else stream_tx_part=1;
    return true;
}
static uint8_t packet_frame_length(size_t bytes) {
    constexpr uint8_t lengths[]={12,16,20,24,32,48,64};
    for(uint8_t length:lengths)if(length>=bytes)return length;
    return 0;
}
static bool packet_receive(const Received &rx,const Header &h,uint32_t now) {
    if(h.type!=Type::Packet)return false;
    Guard g;
    if(!packet_ready() || h.session!=engine.Session()){++status.session_rejects;return true;}
    ++packet_status.rx_frames;expire_packet(now);
    const Frame &frame=rx.frame;
    if(frame.length<HeaderBytes+PacketFragmentHeaderBytes){++packet_status.invalid;return true;}
    const uint8_t *body=frame.data+HeaderBytes;
    const uint16_t length=get16(body+2);
    const size_t offset=size_t(body[1])*PacketFragmentBytes;
    if(body[0]!=packet_record || !length || length>SRNOS_CAN_ROUTER_LINK_PACKET_MAX_BYTES || offset>=length) {
        ++packet_status.invalid;return true;
    }
    const size_t bytes=size_t(length)-offset>PacketFragmentBytes?PacketFragmentBytes:size_t(length)-offset;
    const size_t end=HeaderBytes+PacketFragmentHeaderBytes+bytes;
    if(frame.length!=packet_frame_length(end) || !tail_zero(frame,end)) {++packet_status.invalid;return true;}
    if(packet_rx_seen && !newer(h.sequence,packet_rx_last)) {
        if(h.sequence==packet_rx_last)++packet_status.duplicates;else ++packet_status.out_of_order;
        return true;
    }
    if(packet_rx_pending && h.sequence!=packet_assembly.sequence) {
        if(!newer(h.sequence,packet_assembly.sequence)){++packet_status.out_of_order;return true;}
        /* The sender never interleaves packets. A newer token supersedes an
         * incomplete older packet; do not concatenate bytes across tokens. */
        retire_packet_rx();++packet_status.dropped;
    }
    const uint32_t age=uint32_t(body[4])+age_ms(now,rx.time);
    if(age>=SRNOS_CAN_ROUTER_LINK_PACKET_MAX_AGE_MS) {
        packet_assembly.sequence=h.sequence;retire_packet_rx();
        ++packet_status.expired;++packet_status.dropped;return true;
    }
    if(!packet_rx_pending) {
        packet_rx_pending=true;packet_rx_parts=0;packet_rx_started=rx.time;
        packet_assembly.length=length;packet_assembly.sequence=h.sequence;
        packet_assembly.time=now-age;
    } else if(packet_assembly.length!=length) {
        retire_packet_rx();++packet_status.invalid;++packet_status.dropped;return true;
    }
    /* Per-fragment queue age is modulo-clock independent. Keep the oldest
     * estimate so reception or Read cannot make stale bytes young again. */
    if(age>age_ms(now,packet_assembly.time))packet_assembly.time=now-age;
    const uint8_t bit=uint8_t(1u<<body[1]);
    if(packet_rx_parts&bit) {
        if(std::memcmp(packet_assembly.data+offset,body+PacketFragmentHeaderBytes,bytes)) {
            retire_packet_rx();++packet_status.invalid;++packet_status.dropped;
        } else ++packet_status.duplicates;
        return true;
    }
    std::memcpy(packet_assembly.data+offset,body+PacketFragmentHeaderBytes,bytes);
    packet_rx_parts|=bit;
    const unsigned parts=(unsigned(length)+PacketFragmentBytes-1u)/PacketFragmentBytes;
    if(packet_rx_parts==uint8_t((1u<<parts)-1u)) {
        if(packet_rx.push(packet_assembly)) {
            ++packet_status.rx_packets;packet_status.rx_token=h.sequence;
        } else {++packet_status.rx_full;++packet_status.dropped;}
        retire_packet_rx();packet_status.rx_depth=uint8_t(packet_rx.count);
    }
    return true;
}
static bool transmit_packet(uint32_t now) {
    Guard g;
    if(!packet_ready() || !elapsed(now,packet_send_after))return false;
    expire_packet(now);
    if(!packet_tx.count)return false;
    const Packet &packet=packet_tx.front();
    const size_t offset=size_t(packet_tx_part)*PacketFragmentBytes;
    const size_t bytes=size_t(packet.length)-offset>PacketFragmentBytes?PacketFragmentBytes:size_t(packet.length)-offset;
    uint8_t body[52]{};body[0]=packet_record;body[1]=packet_tx_part;put16(body+2,packet.length);
    body[4]=uint8_t(age_ms(now,packet.time));
    std::memcpy(body+PacketFragmentHeaderBytes,packet.data+offset,bytes);
    Frame frame{};
    if(!EncodeFrame(BuildRole,Type::Packet,packet.sequence,engine.Session(),body,
                    PacketFragmentHeaderBytes+bytes,frame) || !push(frame))return false;
    ++packet_status.tx_frames;packet_send_after=now+1u;
    if(offset+bytes==packet.length) {
        ++packet_status.tx_packets;packet_status.tx_token=packet.sequence;
        packet_tx.pop();packet_tx_part=0;packet_status.tx_depth=uint8_t(packet_tx.count);
    } else ++packet_tx_part;
    return true;
}
struct Parsed { Sample sample; uint8_t age; bool valid, deliver, accepted; };
static void business(const Received &rx,const Header &h,uint32_t now) {
    if(!ready || h.session!=engine.Session()){++status.session_rejects;return;}
    const Frame &f=rx.frame;
    if(h.type==Type::EventAck || h.type==Type::EventReject) {
        const bool rejected=h.type==Type::EventReject;const size_t end=rejected?20u:16u;
        if(BuildRole!=SRNOS_CAN_ROUTER_LINK_MASTER || f.length<end || !tail_zero(f,end) ||
           (!rejected && f.data[15]!=0)) {++status.invalid_packets;return;}
        if(event_active && get16(f.data+12)==event_sequence && f.data[14]==active_event.record+1u &&
           (!rejected || get32(f.data+16)==active_event.device_generation)) {
            const uint8_t entity=engine.Records()[active_event.record].entity;event_active=false;
            if(rejected){++status.event_timeouts;isolate_device(entity,SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT,now);}
            else ++status.event_acked;
        }
        return;
    }
    const bool event=h.type==Type::Event;
    if((h.type!=Type::Data && !event) || f.length<13 || (event && BuildRole!=SRNOS_CAN_ROUTER_LINK_ROUTER)) {
        ++status.invalid_packets;return;
    }
    const unsigned count=f.data[12];Parsed parsed[4]{};size_t offset=13;
    if(!count || count>4 || (event && count!=1)){++status.invalid_packets;return;}
    const Record *rs=engine.Records();
    for(unsigned i=0;i<count;++i) {
        if(offset+8>f.length || !f.data[offset] || f.data[offset]>engine.RecordCount()) {++status.invalid_packets;return;}
        auto &p=parsed[i];p.valid=true;p.sample.record=uint8_t(f.data[offset]-1u);
        p.sample.sequence=get16(f.data+offset+1);p.age=f.data[offset+3];
        p.sample.device_generation=get32(f.data+offset+4);offset+=8;
        const Record &r=rs[p.sample.record];
        if(r.kind!=RecordKind::Business || offset+r.route.length>f.length){++status.invalid_packets;return;}
        if(r.route.direction!=(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER?SRNOS_CAN_ROUTE_RX:SRNOS_CAN_ROUTE_TX) ||
           r.route.delivery!=(event?SRNOS_CAN_ROUTE_EVENT:SRNOS_CAN_ROUTE_PERIODIC))p.valid=false;
        for(unsigned j=0;j<i;++j)if(rs[parsed[j].sample.record].entity==r.entity)p.valid=false;
        std::memcpy(p.sample.data,f.data+offset,r.route.length);offset+=r.route.length;
        if(!group_payload_valid(r,p.sample.data))p.valid=false;
        if(r.route.group_slot<4)
            for(unsigned slot=0;slot<4;++slot)if(slot!=r.route.group_slot &&
                (p.sample.data[2*slot] || p.sample.data[2*slot+1]))p.valid=false;
        if(r.route.match_mask && (p.sample.data[r.route.match_offset]&r.route.match_mask)!=r.route.match_value)p.valid=false;
        if(!p.valid)++status.invalid_packets;
    }
    if(!tail_zero(f,offset)){++status.invalid_packets;return;}
    if(event && event_seen && h.sequence==last_event_sequence) {
        const Sample &s=parsed[0].sample;
        if(s.record!=last_event_record || s.sequence!=last_event.sequence ||
           s.device_generation!=last_event.device_generation ||
           std::memcmp(s.data,last_event.data,rs[s.record].route.length)!=0) {++status.invalid_packets;return;}
        ack_pending=true;ack_sequence=h.sequence;ack_record=last_event_record;ack_rejected=last_event_rejected;return;
    }
    if(event?event_seen&&!newer(h.sequence,last_event_sequence):data_seen&&!newer(h.sequence,last_data_sequence))return;
    for(unsigned i=0;i<count;++i) {
        auto &p=parsed[i];const Record &r=rs[p.sample.record];const unsigned idx=p.sample.record;
        auto &d=devices[r.entity-1u];const uint32_t age=uint32_t(p.age)+age_ms(now,rx.time);
        if(!p.valid || age>=SampleTtlMs || (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && !device_open(r.entity)) ||
           p.sample.device_generation!=d.status.generation) {
            ++status.sample_dropped;++d.status.rejected_samples;continue;
        }
        if(sink_seen[idx] && !newer(p.sample.sequence,sink_seq[idx]))continue;
        const bool gap=sink_seen[idx] && p.sample.sequence!=uint16_t(sink_seq[idx]+1u);
        if(gap)++status.sample_gaps;
        p.sample.time_us=micros();p.deliver=true;
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER) {
            SRNOS_CANFrame frame{};frame.id=r.route.id;frame.flags=r.route.flags;frame.dlc=r.route.length;
            std::memcpy(frame.data,p.sample.data,r.route.length);
            if(gap){++status.feedback_gaps;SRNOS_CANRouterCoreNoteRxGap(uint8_t(0x80u+r.channel),&frame);}
            SRNOS_CANRouterCoreOnRxFrame(uint8_t(0x80u+r.channel),&frame,now-age);
            trace(SRNOS_CAN_ROUTER_LINK_TRACE_MASTER_FEEDBACK,p.sample);p.accepted=true;
        } else {
            /* Arrival freshness is independent of downstream queue admission. */
            command_seen[idx]=true;command_at[idx]=now-age;
            std::memcpy(command_payload[idx],p.sample.data,r.route.length);
        }
    }
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER)for(unsigned i=0;i<count;++i) {
        auto &p=parsed[i];if(!p.deliver)continue;const Record &r=rs[p.sample.record];
        SRNOS_CANFrame frame{};frame.id=r.route.id;frame.flags=r.route.flags;frame.dlc=r.route.length;
        std::memcpy(frame.data,p.sample.data,r.route.length);
        if(r.route.group_slot<4) {
            bool handled=false;
            for(unsigned j=0;j<i;++j) {
                const auto &prior=rs[parsed[j].sample.record];
                if(parsed[j].deliver && prior.route.group_slot<4 && prior.channel==r.channel &&
                   prior.route.id==r.route.id && prior.route.flags==r.route.flags){handled=true;p.accepted=parsed[j].accepted;break;}
            }
            if(handled)continue;
            (void)compose_group(r.channel,r.route.id,r.route.flags,frame);
        }
        const uint32_t age=uint32_t(p.age)+age_ms(now,rx.time);
        p.accepted=SRNOS_CANRouterCorePostForwarded(r.channel,&frame,SampleTtlMs-age)==0;
        if(p.accepted)++status.forwarded_frames;
    }
    for(unsigned i=0;i<count;++i) {
        auto &p=parsed[i];if(!p.deliver)continue;
        if(!p.accepted){++status.sample_dropped;continue;}
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
            trace(SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND,p.sample);queue_receipt(p.sample,SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_COMMAND);
        }
        sink_seen[p.sample.record]=true;sink_seq[p.sample.record]=p.sample.sequence;++status.rx_samples;
    }
    if(event) {
        event_seen=true;last_event_sequence=h.sequence;last_event_record=parsed[0].sample.record;last_event=parsed[0].sample;
        last_event_rejected=!parsed[0].accepted;ack_pending=true;ack_sequence=h.sequence;ack_record=last_event_record;
        ack_rejected=last_event_rejected;
        if(ack_rejected && parsed[0].deliver)
            isolate_device(rs[last_event_record].entity,SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT,now);
    } else {data_seen=true;last_data_sequence=h.sequence;}
}
static size_t append(uint8_t *body,size_t offset,const Sample &sample,uint32_t now) {
    const auto &r=engine.Records()[sample.record].route;
    body[offset++]=uint8_t(sample.record+1);put16(body+offset,sample.sequence);offset+=2;
    body[offset++]=uint8_t(age_ms(now,sample.time));put32(body+offset,sample.device_generation);offset+=4;
    std::memcpy(body+offset,sample.data,r.length);return offset+r.length;
}
static bool transmit_business(uint32_t now) {
    Frame frame{};uint8_t body[52]{};
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && ack_pending) {
        put16(body,ack_sequence);body[2]=uint8_t(ack_record+1);
        if(ack_rejected){body[3]=uint8_t(SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT);put32(body+4,last_event.device_generation);}
        EncodeFrame(BuildRole,ack_rejected?Type::EventReject:Type::EventAck,ack_sequence,engine.Session(),body,ack_rejected?8u:4u,frame);
        if(!push(frame))return false;ack_pending=false;return true;
    }
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER) {
        if(!event_active) {
            /* An event never attempted has a known non-delivery outcome. Its
             * queue age must not reset an otherwise healthy peer device. */
            while(events.count && age_ms(now,events.front().time)>=SampleTtlMs) {
                ++status.event_timeouts;++devices[engine.Records()[events.front().record].entity-1u].status.event_failures;
                events.pop();
            }
            Guard g;if(events.count) {
                active_event=events.front();events.pop();event_active=true;
                ++event_sequence;event_started=now;event_next=now;
            }
        }
        if(event_active && elapsed(now,event_next)) {
            if(age_ms(now,event_started)>=EventDeadlineMs || age_ms(now,active_event.time)>=SampleTtlMs) {
                ++status.event_timeouts;
                isolate_device(engine.Records()[active_event.record].entity,SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_EVENT,now);
                event_active=false;return false;
            }
            body[0]=1;const size_t length=append(body,1,active_event,now);
            EncodeFrame(BuildRole,Type::Event,event_sequence,engine.Session(),body,length,frame);
            if(!push(frame))return false;
            if(event_next!=event_started)++status.event_retries;else ++status.tx_samples;
            event_next=now+EventRetryMs;return true;
        }
    }
    Guard g;
    while(samples.count && age_ms(now,samples.front().time)>=SampleTtlMs){samples.pop();++status.sample_dropped;}
    if(!samples.count)return false;
    /* FIFO preserves samples. Repeated entities end this packet rather than
     * overwriting older feedback or duplicating an entity in a large frame. */
    unsigned count=0;size_t length=1;uint8_t entities[4]{};
    while(count<samples.count && count<4) {
        const auto &s=samples.values[(samples.head+count)%SampleCapacity];
        const Record &r=engine.Records()[s.record];bool repeat=false;
        for(unsigned j=0;j<count;++j)repeat|=entities[j]==r.entity;
        if(repeat || length+8+r.route.length>52)break;
        if(age_ms(now,s.time)>=SampleTtlMs)break;
        entities[count]=r.entity;length=append(body,length,s,now);++count;
    }
    if(!count)return false;body[0]=uint8_t(count);
    EncodeFrame(BuildRole,Type::Data,uint16_t(data_sequence+1u),engine.Session(),body,length,frame);
    if(!push(frame))return false;
    ++data_sequence;status.tx_samples+=count;
    while(count--) {
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER)queue_receipt(samples.front(),SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_FEEDBACK);
        samples.pop();
    }
    return true;
}
} // namespace SRNOS::CAN::RouterLink::Detail

using namespace SRNOS::CAN::RouterLink;
using namespace SRNOS::CAN::RouterLink::Detail;
extern "C" bool SRNOS_CANRouterLinkPrepare(void) {
    if(prepared)return false;
    config=*SRNOS_CANRouterLinkDeclaredConfig();
    if(config.role==SRNOS_CAN_ROUTER_LINK_DISABLED){prepared=true;return true;}
    uint8_t mask=0;
    for(unsigned bus=1;bus<=4;++bus) {
        const auto *c=SRNOS_CANControllerConfigOf(uint8_t(bus));
        if(bus!=config.local_controller && c && c->mode==SRNOS_CAN_MODE_CLASSIC && c->nominal_bitrate==1000000 &&
           !SRNOS_CANRouterCoreHasRegistrations(uint8_t(bus)))mask|=uint8_t(1u<<(bus-1));
    }
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
    Manifest manifest{};
    std::memset(source_adapter,0xff,sizeof(source_adapter));
    if(!SRNOS_CANRouterCoreVisitRemoteDescriptors(describe,&manifest) ||
       !SRNOS_CANRouterCoreVisitRemoteStops(describe_stop,&manifest))return false;
    if(stream_bound && stream_binding.requested_period_ms) {
        if(manifest.count==MaxRecords)return false;
        auto &r=manifest.records[manifest.count++];r.kind=RecordKind::Stream;r.channel=0;r.entity=++manifest.next_entity;
        r.stream={stream_binding.kind,stream_binding.requested_period_ms};
    }
    if(packet_bound) {
        if(manifest.count==MaxRecords)return false;
        auto &r=manifest.records[manifest.count++];r.kind=RecordKind::Packet;r.channel=0;r.entity=++manifest.next_entity;
        r.packet={packet_binding.kind,packet_binding.requested_port,packet_binding.flags};
    }
    if(!valid_map(manifest.records,manifest.count,nullptr) ||
       !engine.Initialize(BuildRole,config.local_controller,config.router_controller,SRNOS_SystemBootId(),mask,
                          manifest.records,manifest.count,valid_map,nullptr))return false;
    for(unsigned bus=1;bus<=4;++bus)if(remote_mask&(1u<<(bus-1)))
        SRNOS_CANRouterCoreSetBackend(uint8_t(0x80u+bus),&remote_ops);
#else
    /* Keep advertised buses reserved throughout discovery and activation. */
    downstream_mask=mask;
    if(!engine.Initialize(BuildRole,config.local_controller,0,SRNOS_SystemBootId(),mask,
                          nullptr,0,valid_map,nullptr))return false;
#endif
    status.generation=1;status.reset_count=1;stop_mode=BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER;
    prepared=true;
    if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER)reset_remote();
    reset_stream();reset_packet();announce(SRNOS_CAN_ROUTER_LINK_EVENT_RESET_REQUIRED);publish();return true;
}
extern "C" SRNOS_CANFDResult SRNOS_CANRouterLinkBindMeter(uint16_t id, SRNOS_CANRouterLinkMeterRx receive, void *user) {
    if (prepared || SRNOS_CAN_ConfigurationFrozen()) return SRNOS_CANFD_FROZEN;
    if (!receive || !user || SRNOS_CANRouterLinkDeclaredConfig()->role == SRNOS_CAN_ROUTER_LINK_DISABLED)
        return SRNOS_CANFD_INVALID;
    if (id > 0x7ffu) return SRNOS_CANFD_INVALID;
    if (id == MasterId || id == RouterId) return SRNOS_CANFD_RESERVED;
    for (auto &meter : meters) {
        if (!meter.receive) {
            meter = {id, receive, user};
            return SRNOS_CANFD_OK;
        }
        if (meter.id == id || meter.user == user)
            return meter.id == id && meter.receive == receive && meter.user == user ?
                SRNOS_CANFD_OK : SRNOS_CANFD_FULL;
    }
    return SRNOS_CANFD_FULL;
}
extern "C" bool SRNOS_CANRouterLinkReceive(uint8_t controller,const Frame *frame,uint32_t now) {
    if(!prepared || config.role==SRNOS_CAN_ROUTER_LINK_DISABLED || controller!=config.local_controller)return false;
    // Independent RX-only device. Never offer either link ID to the meter callback.
    if (frame && frame->id != MasterId && frame->id != RouterId) {
        for (const auto &meter : meters)
            if (meter.receive && frame->id == meter.id && meter.receive(frame, now, meter.user)) return true;
    }
    const unsigned dlc=frame?dlc_index(frame->length):16u;
    bool notify;
    {
        Guard g;
        if(!frame || frame->id!=(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER?RouterId:MasterId)) {
            ++status.invalid_packets;return true;
        }
        if(dlc<16)++traffic.rx_dlc_frames[dlc];
        notify=received.count==0;
        if(received.count==RxCapacity){received.pop();++status.rx_overflow;}
        auto &slot=received.values[(received.head+received.count)%RxCapacity];
        slot.frame=*frame;
        slot.time=now;
        slot.time_us=micros();
        ++received.count;
        ++status.rx_packets;
    }
    if(notify)wake();
    return true;
}
extern "C" void SRNOS_CANRouterLinkNoteTxComplete(uint8_t controller) {
    if(!prepared || config.role==SRNOS_CAN_ROUTER_LINK_DISABLED)return;
    Guard g;
    if(controller==config.local_controller){if(inflight)--inflight;}
    else if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && controller>=1 && controller<=4)++downstream_completed[controller-1u];
}
extern "C" bool SRNOS_CANRouterLinkOwnsDownstream(SRNOS_CANChannel ch) {
    if constexpr (BuildRole!=SRNOS_CAN_ROUTER_LINK_ROUTER)return false;
    Guard g;return ch>=1 && ch<=4 && (downstream_mask&(1u<<(ch-1)));
}
extern "C" bool SRNOS_CANRouterLinkReadyForChannel(SRNOS_CANChannel ch) {
    Guard g;
    if(ch>=0x81 && ch<=0x84)return prepared && ready && BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && (remote_mask&(1u<<(ch-0x81u)));
    if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER)return true;
    return !(ch>=1 && ch<=4 && (downstream_mask&(1u<<(ch-1)))) ||
           (!downstream[ch-1u].blocked && (ready || stop_mode));
}
extern "C" bool SRNOS_CANRouterLinkCanTransmitFrame(SRNOS_CANChannel ch,const SRNOS_CANFrame *frame) {
    if(!frame)return false;SRNOS_CANFrame copy=*frame;return SRNOS_CANRouterLinkFilterTransmitFrame(ch,&copy);
}
extern "C" bool SRNOS_CANRouterLinkFilterTransmitFrame(SRNOS_CANChannel ch,SRNOS_CANFrame *frame) {
    Guard g;
    if(!frame)return false;
    if(ch>=0x81 && ch<=0x84)return SRNOS_CANRouterLinkReadyForChannel(ch);
    if constexpr (BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER)return true;
    if(!SRNOS_CANRouterLinkOwnsDownstream(ch))return true;
    if(downstream[ch-1u].blocked)return false;
    if(ready) {
        for(size_t i=0;i<engine.RecordCount();++i) {
            const auto &r=engine.Records()[i];
            if(r.kind!=RecordKind::Business || r.channel!=ch || r.route.direction!=SRNOS_CAN_ROUTE_TX ||
               !matches(r.route,*frame) || device_open(r.entity))continue;
            if(r.route.group_slot<4) {
                frame->data[2u*r.route.group_slot]=frame->data[2u*r.route.group_slot+1u]=0;
            } else {
                bool stop=false;
                for(size_t j=0;j<engine.RecordCount();++j) {
                    const auto &s=engine.Records()[j];
                    if(s.kind==RecordKind::Stop && s.entity==r.entity && same_frame(s.stop,*frame))stop=true;
                }
                if(!stop)return false;
            }
        }
        return true;
    }
    if(!stop_mode)return false;
    for(size_t i=0;i<engine.RecordCount();++i) {
        const auto &r=engine.Records()[i];
        if(r.kind==RecordKind::Stop && r.channel==ch && same_frame(r.stop,*frame))return true;
    }
    return false;
}
extern "C" void SRNOS_CANRouterLinkObserveClassic(SRNOS_CANChannel ch,const SRNOS_CANFrame *frame,uint32_t now) {
    Guard g;if(!ready || BuildRole!=SRNOS_CAN_ROUTER_LINK_ROUTER || !frame || !SRNOS_CANRouterLinkOwnsDownstream(ch))return;
    for(size_t i=0;i<engine.RecordCount();++i) {
        const auto &r=engine.Records()[i];
        if(r.kind!=RecordKind::Business || r.channel!=ch || r.route.direction!=SRNOS_CAN_ROUTE_RX || !matches(r.route,*frame))continue;
        Sample s{};s.time=now;s.time_us=micros();s.record=uint8_t(i);s.sequence=++source_seq[i];
        s.device_generation=devices[r.entity-1u].status.generation;std::memcpy(s.data,frame->data,frame->dlc);
        if(samples.count==SampleCapacity){samples.pop();++status.sample_dropped;}
        (void)samples.push(s);trace(SRNOS_CAN_ROUTER_LINK_TRACE_ROUTER_FEEDBACK,s);wake();break;
    }
}
extern "C" uint32_t SRNOS_CANRouterLinkNextWait(uint8_t controller,uint32_t) {
    if(!prepared || config.role==SRNOS_CAN_ROUTER_LINK_DISABLED || controller!=config.local_controller)return UINT32_MAX;
    /* RX can refill a nonempty queue during a bounded service pass. An
     * enqueue after this check observes empty and posts a retained event. */
    Guard g;
    return received.count?0u:1u;
}
extern "C" void SRNOS_CANRouterLinkService(uint8_t controller,uint32_t now) {
    if(!prepared || config.role==SRNOS_CAN_ROUTER_LINK_DISABLED || controller!=config.local_controller)return;
    now=refresh(now);
    /* Discovery can last indefinitely with the cable disconnected. Native
     * retry must also run there, not only after a once-READY protocol fault. */
    { Guard g;
      (void)SRNOS_FDCANRetryRecovery(controller,now);
      if(BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER)
          for(size_t i=0;i<engine.RecordCount();++i) {
              const auto &r=engine.Records()[i];
              if(can_record(r) && r.channel>=1 && r.channel<=3)(void)SRNOS_FDCANRetryRecovery(r.channel,now);
          }
    }
    engine.Tick(now);
    if(engine.Ready() && !SRNOS_FDCANIsReady(controller))fault(Failure::BackendError);
    maintain_downstream(now);
    const auto diag=SRNOS_FDCANGetDiag(controller);
    if(diag.recovery_completed!=recovery_completed) {
        recovery_completed=diag.recovery_completed;
        if(engine.Ready())fault(Failure::BackendError);
        /* Native recovery has aborted/cleared the hardware queues. Before
         * READY only idempotent control packets existed; release their credits
         * and let the frozen handshake retry. No business replay is allowed. */
        else { Guard g;inflight=0; }
    }
    for(unsigned n=0;n<RxCapacity;++n) {
        Received rx;
        { Guard g;if(!received.count)break;rx=received.front();received.pop(); }
        now=refresh(now);
        Header h{};
        if(!DecodeHeader(rx.frame,h))++status.invalid_packets;
        else if(!engine.OnDecodedFrame(rx.frame,h,now) && !measurement(rx,h,now) && !device_message(rx,h,now) &&
                !stream_receive(rx,h,now) && !packet_receive(rx,h,now))business(rx,h,now);
        engine.Tick(now);
        if(engine.GetState()==State::Fault){clean_fault(now);break;}
        /* A READY transition must open the gate before the next queued frame. */
        if(!ready)publish();
    }
    /* Freshness belongs to the source entity, not downstream admission.
     * An expired command closes only that entity; peer devices and inputs
     * retain their session and continue independently. */
    if(ready && BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER)
        for(size_t i=0;i<engine.RecordCount();++i) {
            const auto &r=engine.Records()[i];
            if(r.kind!=RecordKind::Business || r.route.direction!=SRNOS_CAN_ROUTE_TX ||
               r.route.delivery!=SRNOS_CAN_ROUTE_PERIODIC || !command_seen[i])continue;
            const uint32_t lease=r.route.period_ms*5u>100u?r.route.period_ms*5u:100u;
            if(age_ms(now,command_at[i])>=lease)
                isolate_device(r.entity,SRNOS_CAN_ROUTER_LINK_DEVICE_REASON_COMMAND_LEASE,now);
        }
    if(engine.GetState()==State::Fault)clean_fault(now);
    stop_outputs(now);restart(now);
    if(status.time_synchronized && age_ms(now,time_valid_at)>300)status.time_synchronized=false;
    expire_stream(now);
    expire_packet(now);
    if(!ready)publish();
    if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER)
        for(unsigned bus=1;bus<=4;++bus)if(remote_mask&(1u<<(bus-1))) {
            const auto ch=uint8_t(0x80u+bus);
            if(ready)SRNOS_CANRouterCoreDrainTx(ch,now);
            else SRNOS_CANRouterCoreTickAdapters(ch,now);
        }
    for(unsigned n=0;n<2;++n) {
        now=refresh(now);
        { Guard g;if(inflight>=2)break; }
        /* ACTIVATE is the peer's permission to begin publishing inputs. Wait
         * for our local reset consumers first, so READY_ACK can open reception
         * immediately. Tick/RX/STOP/recovery above still progress every round;
         * the native worker retains its bounded 1 ms wait while ACK is pending. */
        if(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && engine.GetState()==State::Activate &&
           status.consumer_pending)break;
        Frame frame{};
        if(engine.PollTx(frame,now)) {if(!push(frame))break;}
        else if(engine.Ready()) {
            if(transmit_measurement(now))continue;
            if(!ready)break;
            if(transmit_device(now))continue;
            /* Finish an admitted pair promptly; otherwise alternate a due
             * stream pair with Classic aggregation. No catch-up/history FIFO. */
            if((stream_tx_pending || stream_prefer) && transmit_stream(now))continue;
            if(transmit_business(now)){stream_prefer=true;continue;}
            if(transmit_stream(now))continue;
            /* Protocol packets spend only residual hardware credits, at most
             * one fragment per ms. Control, measurements, motor and INS keep
             * their existing ordering/quota. Congestion expires a packet
             * instead of extending motor latency or closing the session. */
            if(!transmit_packet(now))break;
        }
        else break;
    }
    if(engine.GetState()==State::Fault)clean_fault(now);publish();
}
extern "C" bool SRNOS_CANRouterLinkGetStatus(SRNOS_CANRouterLinkStatus *out) {
    if(!out || !prepared)return false;Guard g;*out=status;return true;
}
extern "C" bool SRNOS_CANRouterLinkBindStream(const SRNOS_CANRouterLinkStreamBinding *binding) {
    if(prepared || stream_bound || SRNOS_CAN_ConfigurationFrozen() || !binding ||
       binding->kind!=SRNOS_CAN_ROUTER_LINK_STREAM_ATTITUDE || binding->requested_period_ms>10 ||
       (binding->available && !binding->capture) || (binding->requested_period_ms && !binding->receive))return false;
    stream_binding=*binding;stream_bound=true;return true;
}
extern "C" bool SRNOS_CANRouterLinkGetStreamStatus(SRNOS_CANRouterLinkStreamStatus *out) {
    if(!out || !prepared)return false;Guard g;*out=stream_status;return true;
}
extern "C" bool SRNOS_CANRouterLinkGetTraffic(SRNOS_CANRouterLinkTraffic *out) {
    if(!out || !prepared)return false;Guard g;*out=traffic;return true;
}
extern "C" bool SRNOS_CANRouterLinkBindPacket(const SRNOS_CANRouterLinkPacketBinding *binding) {
    if(prepared || packet_bound || SRNOS_CAN_ConfigurationFrozen() || !binding ||
       binding->kind!=SRNOS_CAN_ROUTER_LINK_PACKET_VT03 || binding->flags!=SRNOS_CAN_ROUTER_LINK_PACKET_DUPLEX)return false;
    const auto role=SRNOS_CANRouterLinkDeclaredConfig()->role;
    if(role==SRNOS_CAN_ROUTER_LINK_MASTER) {
        if(binding->requested_port<1 || binding->requested_port>5 || binding->requested_port==3 || binding->available_port_mask)return false;
    } else if(role==SRNOS_CAN_ROUTER_LINK_ROUTER) {
        if(binding->requested_port || !binding->available_port_mask || (binding->available_port_mask&~0x1bu))return false;
    } else return false;
    packet_binding=*binding;packet_bound=true;return true;
}
extern "C" SRNOS_CANRouterLinkPacketResult SRNOS_CANRouterLinkPacketWrite(const uint8_t *payload,uint16_t length) {
    if(!payload || !length || length>SRNOS_CAN_ROUTER_LINK_PACKET_MAX_BYTES)return SRNOS_CAN_ROUTER_LINK_PACKET_INVALID;
    Guard g;if(!packet_ready())return SRNOS_CAN_ROUTER_LINK_PACKET_NOT_READY;
    const uint32_t now=SRNOS_TimeMs();expire_packet(now);
    if(packet_tx.count==SRNOS_CAN_ROUTER_LINK_PACKET_QUEUE_DEPTH){++packet_status.tx_full;return SRNOS_CAN_ROUTER_LINK_PACKET_FULL;}
    /* Fill the uncommitted slot directly while guarded; avoid a 320-byte
     * temporary on the service worker stack. Publication is the final count. */
    Packet &packet=packet_tx.values[(packet_tx.head+packet_tx.count)%SRNOS_CAN_ROUTER_LINK_PACKET_QUEUE_DEPTH];
    packet.time=now;packet.length=length;packet.sequence=++packet_tx_sequence;
    std::memcpy(packet.data,payload,length);++packet_tx.count;packet_status.tx_depth=uint8_t(packet_tx.count);
    wake();return SRNOS_CAN_ROUTER_LINK_PACKET_OK;
}
extern "C" SRNOS_CANRouterLinkPacketResult SRNOS_CANRouterLinkPacketRead(uint8_t *payload,uint16_t capacity,
    uint16_t *length,SRNOS_CANRouterLinkPacketContext *context) {
    if(!payload || !length || !context)return SRNOS_CAN_ROUTER_LINK_PACKET_INVALID;
    *length=0;*context={};
    Guard g;if(!packet_ready())return SRNOS_CAN_ROUTER_LINK_PACKET_NOT_READY;
    const uint32_t now=SRNOS_TimeMs();expire_packet(now);
    if(!packet_rx.count)return SRNOS_CAN_ROUTER_LINK_PACKET_EMPTY;
    const Packet &packet=packet_rx.front();
    if(capacity<packet.length)return SRNOS_CAN_ROUTER_LINK_PACKET_INVALID;
    std::memcpy(payload,packet.data,packet.length);*length=packet.length;
    context->session=engine.Session();context->generation=status.generation;
    context->age_ms=age_ms(now,packet.time);context->sequence=packet.sequence;context->port=packet_status.port;
    context->received_ms=now-context->age_ms;
    packet_rx.pop();packet_status.rx_depth=uint8_t(packet_rx.count);return SRNOS_CAN_ROUTER_LINK_PACKET_OK;
}
extern "C" bool SRNOS_CANRouterLinkGetPacketStatus(SRNOS_CANRouterLinkPacketStatus *out) {
    if(!out || !prepared)return false;Guard g;*out=packet_status;
    out->active=packet_ready();out->tx_depth=uint8_t(packet_tx.count);out->rx_depth=uint8_t(packet_rx.count);return true;
}
extern "C" SRNOS_CANRouterLinkResult SRNOS_CANRouterLinkSubscribe(SRNOS_CANRouterLinkConsumer *out) {
    if(prepared || SRNOS_CAN_ConfigurationFrozen())return SRNOS_CAN_ROUTER_LINK_FROZEN;
    if(!out || consumer_count>=8 || SRNOS_CANRouterLinkDeclaredConfig()->role==SRNOS_CAN_ROUTER_LINK_DISABLED)return SRNOS_CAN_ROUTER_LINK_INVALID;
    *out=++consumer_count;return SRNOS_CAN_ROUTER_LINK_OK;
}
extern "C" bool SRNOS_CANRouterLinkPollEvent(SRNOS_CANRouterLinkConsumer id,SRNOS_CANRouterLinkEvent *out) {
    Guard g;if(!out || !prepared || !id || id>consumer_count)return false;
    auto &c=consumers[id-1];
    if(c.acknowledged!=status.generation) {
        *out={status.generation,SRNOS_CAN_ROUTER_LINK_EVENT_RESET_REQUIRED,reset_reason,engine.Session(),0,0};return true;
    }
    for(unsigned i=0;i<MaxRecords;++i)if(c.device_pending&(UINT64_C(1)<<i)) {
        const auto &d=devices[i];
        *out={d.status.generation,SRNOS_CAN_ROUTER_LINK_EVENT_DEVICE_RESET_REQUIRED,SRNOS_CAN_ROUTER_LINK_FAILURE_BACKEND_ERROR,
              engine.Session(),d.status.channel,d.status.entity};return true;
    }
    if(c.seen==event_serial)return false;c.seen=event_serial;*out=latest_event;return true;
}
extern "C" bool SRNOS_CANRouterLinkAcknowledgeReset(SRNOS_CANRouterLinkConsumer id,uint32_t generation) {
    Guard g;if(!prepared || !id || id>consumer_count || generation!=status.generation)return false;
    consumers[id-1].acknowledged=generation;consumers[id-1].seen=event_serial;wake();return true;
}
extern "C" bool SRNOS_CANRouterLinkGetDeviceStatus(uint8_t entity,SRNOS_CANRouterLinkDeviceStatus *out) {
    Guard g;if(!out || !prepared || !engine.Ready() || !device_session || device_session!=engine.Session() ||
        !entity || entity>MaxRecords || !devices[entity-1u].declared)return false;
    *out=devices[entity-1u].status;return true;
}
extern "C" bool SRNOS_CANRouterLinkAcknowledgeDeviceReset(SRNOS_CANRouterLinkConsumer id,uint8_t entity,uint32_t generation,uint64_t session) {
    Guard g;if(!prepared || !ready || BuildRole!=SRNOS_CAN_ROUTER_LINK_MASTER || !id || id>consumer_count ||
        !engine.Ready() || !device_session || session!=device_session || session!=engine.Session() ||
        consumers[id-1u].acknowledged!=status.generation ||
        !entity || entity>MaxRecords || !devices[entity-1u].declared || generation!=devices[entity-1u].status.generation ||
        !(consumers[id-1u].device_pending&(UINT64_C(1)<<(entity-1u))))return false;
    consumers[id-1u].device_pending&=~(UINT64_C(1)<<(entity-1u));
    devices[entity-1u].notify_at=SRNOS_TimeMs();wake();return true;
}
extern "C" bool SRNOS_CANRouterLinkReadTrace(uint32_t *cursor,SRNOS_CANRouterLinkTrace *out) {
    Guard g;if(!cursor || !out || *cursor==trace_sequence)return false;
    if(uint32_t(trace_sequence-*cursor)>64)*cursor=trace_sequence-64;
    *out=traces[*cursor%64];++*cursor;return true;
}
