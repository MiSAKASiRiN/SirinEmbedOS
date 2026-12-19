#include "router_link_protocol.hpp"
#include "SirinEmbedOS/Core/C/Endian.h"
#include "SirinEmbedOS/Core/C/CRC32.h"
#include <cstring>

namespace SRNOS::CAN::RouterLink {
namespace {
constexpr uint32_t RetryMs=20, HelloMs=20, HeartbeatMs=50, PeerTimeoutMs=250, TransactionMs=3000;
constexpr size_t RecordsPerPacket=3;
uint8_t wireLength(size_t size) {
    constexpr uint8_t lengths[]={12,16,20,24,32,48,64};
    for (auto n:lengths) if (n>=size) return n;
    return 0;
}
bool known(Type type) {
    const auto value=static_cast<uint8_t>(type);
    return (value>=1 && value<=12) || (value>=32 && value<=35) || (value>=40 && value<=42) ||
           type==Type::StreamFirst || type==Type::StreamSecond || type==Type::Packet ||
           (value>=56 && value<=58);
}
bool reached(uint32_t now,uint32_t due) { return static_cast<int32_t>(now-due)>=0; }
uint32_t waitUntil(uint32_t now,uint32_t due) { return reached(now,due)?0:due-now; }
uint16_t get16(const uint8_t *p) { uint16_t v{}; (void)SRNOS_Endian_LoadLE16(SRNOS_Memory_Bytes(p,2),0,&v);return v; }
uint32_t get32(const uint8_t *p) { uint32_t v{}; (void)SRNOS_Endian_LoadLE32(SRNOS_Memory_Bytes(p,4),0,&v);return v; }
uint64_t get64(const uint8_t *p) { uint64_t v{}; (void)SRNOS_Endian_LoadLE64(SRNOS_Memory_Bytes(p,8),0,&v);return v; }
void put16(uint8_t *p,uint16_t v) { (void)SRNOS_Endian_StoreLE16(SRNOS_Memory_MutableBytes(p,2),0,v); }
void put32(uint8_t *p,uint32_t v) { (void)SRNOS_Endian_StoreLE32(SRNOS_Memory_MutableBytes(p,4),0,v); }
void put64(uint8_t *p,uint64_t v) { (void)SRNOS_Endian_StoreLE64(SRNOS_Memory_MutableBytes(p,8),0,v); }
uint64_t sessionOf(uint64_t master,uint64_t router) {
    /* Non-cryptographic session separation, not authentication. Both attempt IDs
     * contribute; random collisions remain possible as with the SDK boot ID. */
    uint64_t value=master ^ ((router<<29)|(router>>35)) ^ UINT64_C(0x9e3779b97f4a7c15);
    value=(value^(value>>30))*UINT64_C(0xbf58476d1ce4e5b9);
    value=(value^(value>>27))*UINT64_C(0x94d049bb133111eb);
    value^=value>>31;
    return value?value:1;
}
bool valid(const Record &record) {
    if (!record.entity) return false;
    if (record.kind==RecordKind::Packet)
        return record.channel==0 && record.packet.kind==PacketKindVT03 &&
               record.packet.port>=1 && record.packet.port<=5 && record.packet.flags==3;
    if (record.kind==RecordKind::Stream)
        return record.channel==0 && record.stream.kind==StreamKindINS &&
               record.stream.period_ms>=1 && record.stream.period_ms<=10;
    if (record.channel<1 || record.channel>4 || record.entity>MaxRecords) return false;
    if (record.kind==RecordKind::Stop) {
        const auto &stop=record.stop;
        return stop.dlc<=8 && !(stop.flags&~SRNOS_CAN_FRAME_FLAG_EXT) &&
            stop.id<=((stop.flags&SRNOS_CAN_FRAME_FLAG_EXT)?0x1fffffffu:0x7ffu);
    }
    if (record.kind!=RecordKind::Business) return false;
    const auto &r=record.route;
    if (r.length>8 ||
        (r.flags&~SRNOS_CAN_FRAME_FLAG_EXT) ||
        r.id>((r.flags&SRNOS_CAN_FRAME_FLAG_EXT)?0x1fffffffu:0x7ffu) ||
        !r.period_ms || r.period_ms>1000 ||
        (r.direction!=SRNOS_CAN_ROUTE_RX && r.direction!=SRNOS_CAN_ROUTE_TX) ||
        r.delivery>SRNOS_CAN_ROUTE_EVENT) return false;
    if (r.match_mask) {
        if (r.direction!=SRNOS_CAN_ROUTE_RX || r.match_offset>=r.length ||
            (r.match_value&~r.match_mask)) return false;
    } else if (r.match_offset || r.match_value) return false;
    if (r.direction==SRNOS_CAN_ROUTE_RX && r.delivery!=SRNOS_CAN_ROUTE_PERIODIC) return false;
    return r.group_slot==SRNOS_CAN_ROUTE_RAW_SLOT ||
        (r.direction==SRNOS_CAN_ROUTE_TX && r.group_slot<4 && r.length==8 &&
         r.delivery==SRNOS_CAN_ROUTE_PERIODIC);
}
bool same(const Record &a,const Record &b) {
    uint8_t left[RecordBytes],right[RecordBytes];
    return EncodeRecord(a,left) && EncodeRecord(b,right) && std::memcmp(left,right,RecordBytes)==0;
}
bool canRecord(const Record &record) {
    return record.kind==RecordKind::Business || record.kind==RecordKind::Stop;
}
} // namespace

bool EncodeFrame(SRNOS_CANRouterLinkRole sender,Type type,uint16_t sequence,
                 uint64_t session,const uint8_t *body,size_t size,Frame &out) {
    if ((sender!=SRNOS_CAN_ROUTER_LINK_MASTER && sender!=SRNOS_CAN_ROUTER_LINK_ROUTER) ||
        !known(type) || !session || size>64-HeaderBytes || (!body && size)) return false;
    Frame frame{};
    frame.id=sender==SRNOS_CAN_ROUTER_LINK_MASTER?MasterId:RouterId;
    frame.flags=SRNOS_CANFD_FRAME_FLAG_BRS;
    frame.length=wireLength(HeaderBytes+size);
    frame.data[0]=Version;frame.data[1]=static_cast<uint8_t>(type);
    put16(frame.data+2,sequence);put64(frame.data+4,session);
    if (size) std::memcpy(frame.data+HeaderBytes,body,size);
    out=frame;
    return true;
}
bool DecodeHeader(const Frame &frame,Header &out) {
    if ((frame.id!=MasterId && frame.id!=RouterId) || frame.length<HeaderBytes || frame.length>64 ||
        frame.length!=wireLength(frame.length) || frame.data[0]!=Version ||
        !(frame.flags&SRNOS_CANFD_FRAME_FLAG_BRS) ||
        (frame.flags&~(SRNOS_CANFD_FRAME_FLAG_BRS|SRNOS_CANFD_FRAME_FLAG_ESI))) return false;
    Header header{static_cast<Type>(frame.data[1]),get16(frame.data+2),get64(frame.data+4)};
    if (!known(header.type) || !header.session) return false;
    out=header;return true;
}
bool EncodeRecord(const Record &record,uint8_t out[RecordBytes]) {
    if (!out || !valid(record)) return false;
    if (record.kind==RecordKind::Packet) {
        std::memset(out,0,RecordBytes);
        out[0]=0x20u;out[1]=record.entity;out[2]=record.packet.kind;
        out[3]=record.packet.port;out[4]=record.packet.flags;return true;
    }
    if (record.kind==RecordKind::Stream) {
        std::memset(out,0,RecordBytes);
        out[0]=0x40u;out[1]=record.entity;out[2]=record.stream.kind;
        put16(out+4,record.stream.period_ms);return true;
    }
    if (record.kind==RecordKind::Stop) {
        const auto &stop=record.stop;
        out[0]=uint8_t(record.channel|0x80u);out[1]=record.entity;put32(out+2,stop.id);
        out[6]=stop.flags;out[7]=stop.dlc;
        for (size_t i=0;i<8;++i) out[8+i]=i<stop.dlc?stop.data[i]:0;
        return true;
    }
    const auto &r=record.route;
    out[0]=record.channel;out[1]=record.entity;put32(out+2,r.id);put16(out+6,r.period_ms);
    out[8]=r.direction;out[9]=r.flags;out[10]=r.length;out[11]=r.match_offset;
    out[12]=r.match_mask;out[13]=r.match_value;out[14]=r.group_slot;out[15]=r.delivery;
    return true;
}
bool DecodeRecord(const uint8_t in[RecordBytes],Record &out) {
    if (!in) return false;
    Record record{};record.entity=in[1];
    if (in[0]==0x20u) {
        record.kind=RecordKind::Packet;record.channel=0;
        record.packet={in[2],in[3],in[4]};
        if (!valid(record)) return false;
        for (size_t i=5;i<RecordBytes;++i) if (in[i]) return false;
        out=record;return true;
    }
    if (in[0]==0x40u) {
        record.kind=RecordKind::Stream;record.channel=0;
        record.stream.kind=in[2];record.stream.period_ms=get16(in+4);
        if (!valid(record) || in[3]) return false;
        for (size_t i=6;i<RecordBytes;++i) if (in[i]) return false;
        out=record;return true;
    }
    record.channel=uint8_t(in[0]&0x7fu);
    if (in[0]&0x80u) {
        record.kind=RecordKind::Stop;record.stop={};
        auto &stop=record.stop;stop.id=get32(in+2);stop.flags=in[6];stop.dlc=in[7];
        if (!valid(record)) return false;
        for (size_t i=0;i<8;++i) {
            if (i<stop.dlc) stop.data[i]=in[8+i];
            else if (in[8+i]) return false;
        }
        out=record;return true;
    }
    record.kind=RecordKind::Business;
    auto &r=record.route;r.id=get32(in+2);r.period_ms=get16(in+6);
    r.direction=in[8];r.flags=in[9];r.length=in[10];r.match_offset=in[11];
    r.match_mask=in[12];r.match_value=in[13];r.group_slot=in[14];r.delivery=in[15];
    if (!valid(record)) return false;
    out=record;return true;
}
uint32_t HashRecords(const Record *records,size_t count) {
    if (count>MaxRecords || (!records && count)) return 0;
    uint8_t bytes[RecordBytes];put16(bytes,static_cast<uint16_t>(count));
    uint32_t hash=SRNOS_CRC32Update(SRNOS_CRC32_INIT,bytes,2);
    for (size_t i=0;i<count;++i) {
        if (!EncodeRecord(records[i],bytes)) return 0;
        hash=SRNOS_CRC32Update(hash,bytes,sizeof(bytes));
    }
    return hash^SRNOS_CRC32_FINAL_XOR;
}

bool Engine::Initialize(SRNOS_CANRouterLinkRole role,uint8_t local_controller,
                        uint8_t expected_router_controller,uint64_t boot_id,
                        uint8_t bus_mask,const Record *records,size_t count,
                        ValidateMapFn validate,void *user) {
    *this=Engine{};
    if (role!=BuildRole ||
        local_controller<1 || local_controller>3 || !boot_id || (bus_mask&0xf0) ||
        count>MaxRecords || (count && !records) ||
        (role==SRNOS_CAN_ROUTER_LINK_MASTER ? (expected_router_controller<1 || expected_router_controller>3) :
                                     (expected_router_controller!=0 || count!=0))) {
        ForceFault(Failure::InvalidConfig);return false;
    }
    for (size_t i=0;i<count;++i) if (!valid(records[i]) ||
        (canRecord(records[i]) && records[i].channel==expected_router_controller)) {
        ForceFault(Failure::MapInvalid);return false;
    }
    local_controller_=local_controller;expected_router_controller_=expected_router_controller;
    boot_id_=attempt_id_=boot_id;bus_mask_=static_cast<uint8_t>(bus_mask&~(1u<<(local_controller-1u)));
    validate_=validate;validate_user_=user;record_count_=static_cast<uint16_t>(count);
    for (size_t i=0;i<count;++i) records_[i]=records[i];
    map_hash_=role==SRNOS_CAN_ROUTER_LINK_MASTER?HashRecords(records_,record_count_):0;
    state_=State::Discover;return true;
}
bool Engine::CanRestart() const {
    if (state_!=State::Fault || generation_==UINT32_MAX) return false;
    switch (failure_) {
    case Failure::HandshakeTimeout: case Failure::HeartbeatTimeout:
    case Failure::PeerRestart: case Failure::PeerFault:
    case Failure::QueueOverflow: case Failure::BackendError: return true;
    default: return false;
    }
}
bool Engine::Restart(uint64_t attempt_id,uint32_t now_ms) {
    if (!CanRestart() || !attempt_id || attempt_id==attempt_id_ || attempt_id==boot_id_) return false;
    ++generation_;attempt_id_=attempt_id;session_=0;
    failure_=Failure::None;
    transaction_start_=last_peer_=0;next_tx_=now_ms;
    received_count_=next_record_=next_sequence_=request_sequence_=last_heartbeat_sequence_=0;
    transaction_started_=pending_reply_=fault_reported_=heartbeat_seen_=false;
    poll_started_=true;reply_={};
    if (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && !map_frozen_) {record_count_=0;map_hash_=0;}
    /* Keep the committed map and peer high-water marks. Runtime owns flushing
     * old data and resetting actuators before this state transition. */
    Enter(State::Discover,now_ms);return true;
}
void Engine::Enter(State state,uint32_t now_ms) {
    state_=state;next_tx_=now_ms;request_sequence_=next_sequence_++;
    if (state==State::Ready) {
        last_peer_=now_ms;heartbeat_seen_=false;transaction_started_=false;
    }
}
void Engine::ForceFault(Failure reason) {
    if (state_==State::Fault) return;
    state_=State::Fault;failure_=reason==Failure::None?Failure::BackendError:reason;
    pending_reply_=false;fault_reported_=false;
}
bool Engine::Reply(Type type,uint16_t sequence,const uint8_t *body,size_t size) {
    pending_reply_=EncodeFrame(BuildRole,type,sequence,session_,body,size,reply_);
    return pending_reply_;
}
bool Engine::Body(const Frame &frame,size_t size) const {
    if (size>64-HeaderBytes || frame.length!=wireLength(HeaderBytes+size)) return false;
    for (size_t i=HeaderBytes+size;i<frame.length;++i) if (frame.data[i]) return false;
    return true;
}
bool Engine::SetPeer(uint64_t attempt_id,uint64_t boot_id,uint32_t generation,uint32_t now_ms) {
    if (!attempt_id || !boot_id) return false;
    bool changed=false;
    if (peer_boot_) {
        if (boot_id==peer_boot_) {
            if (generation<peer_generation_) return false;
            if (generation==peer_generation_) {
                /* Same generation cannot identify two attempts. Treat a
                 * conflicting or reordered identity as invalid discovery. */
                if (attempt_id!=peer_attempt_) return false;
            } else changed=true;
        } else {
            /* RX queues are flushed at recovery. Remember the preceding power
             * cycle as well to reject its late HELLO after a peer reboot. */
            if (boot_id==retired_peer_boot_) return false;
            changed=true;retired_peer_boot_=peer_boot_;
        }
    }
    peer_boot_=boot_id;peer_attempt_=attempt_id;peer_generation_=generation;
    if (changed) {
        /* Discovery is only a candidate: replacing it avoids two recovering
         * peers chasing one another's generations. A bound transaction or
         * READY session must first let runtime stop outputs and purge queues. */
        if (state_!=State::Discover) {ForceFault(Failure::PeerRestart);return false;}
        pending_reply_=false;session_=0;received_count_=next_record_=0;
        if (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && !map_frozen_) {record_count_=0;map_hash_=0;}
        next_tx_=now_ms;
    }
    session_=BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER?sessionOf(attempt_id_,peer_attempt_):sessionOf(peer_attempt_,attempt_id_);
    return true;
}
bool Engine::ValidateMap() const {
    if (received_count_!=record_count_ || HashRecords(records_,record_count_)!=map_hash_) return false;
    for (size_t i=0;i<record_count_;++i) {
        const auto &r=records_[i];
        if (!valid(r)) return false;
        if (canRecord(r) &&
            (!(bus_mask_&(1u<<(r.channel-1u))) || r.channel==local_controller_)) return false;
    }
    return map_frozen_ || !validate_ || validate_(records_,record_count_,validate_user_);
}

bool Engine::OnFrame(const Frame &frame,uint32_t now_ms) {
    Header header;
    return DecodeHeader(frame,header) && OnDecodedFrame(frame,header,now_ms);
}
bool Engine::OnDecodedFrame(const Frame &frame,const Header &header,uint32_t now_ms) {
    if (state_==State::Disabled ||
        frame.id!=(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER?RouterId:MasterId)) return false;
    if (header.type==Type::Data || header.type==Type::Event || header.type==Type::EventAck ||
        header.type==Type::TimeRequest || header.type==Type::TimeResponse || header.type==Type::AppliedReceipt ||
        header.type==Type::StreamFirst || header.type==Type::StreamSecond || header.type==Type::Packet ||
        header.type==Type::EventReject || header.type==Type::DeviceState ||
        header.type==Type::DeviceAck || header.type==Type::DeviceReset) return false;
    if (state_==State::Fault) return true;
    const uint8_t *body=frame.data+HeaderBytes;
    if (header.type==Type::Hello) {
        if (!Body(frame,20) || !get64(body+8) || body[0]!=(BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER?SRNOS_CAN_ROUTER_LINK_ROUTER:SRNOS_CAN_ROUTER_LINK_MASTER) ||
            body[1]<1 || body[1]>3 || (body[3]&0xf0) || !get16(body+4) || body[6] || body[7] ||
            (body[0]==SRNOS_CAN_ROUTER_LINK_ROUTER?body[2]!=0:(body[2]<1 || body[2]>3))) return false;
        if ((BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER && body[1]!=expected_router_controller_) ||
            (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER && body[2]!=local_controller_)) {
            ForceFault(Failure::PeerMismatch);return true;
        }
        if (!SetPeer(header.session,get64(body+8),get32(body+16),now_ms) || Ready()) return true;
        if (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) {
            uint8_t caps[28]{};put64(caps,peer_attempt_);caps[8]=local_controller_;caps[9]=bus_mask_;
            put16(caps+10,MaxRecords);put64(caps+16,boot_id_);put32(caps+24,generation_);
            pending_reply_=EncodeFrame(BuildRole,Type::Capabilities,header.sequence,attempt_id_,caps,sizeof(caps),reply_);
        }
        return true;
    }
    if (header.type==Type::Capabilities) {
        if (BuildRole!=SRNOS_CAN_ROUTER_LINK_MASTER || !Body(frame,28) || get64(body)!=attempt_id_ || !get64(body+16) ||
            body[8]<1 || body[8]>3 || (body[9]&0xf0) || body[12] || body[13] || body[14] || body[15]) return false;
        if (body[8]!=expected_router_controller_ || get16(body+10)<record_count_) {
            ForceFault(Failure::PeerMismatch);return true;
        }
        if (!SetPeer(header.session,get64(body+16),get32(body+24),now_ms)) return true;
        for (size_t i=0;i<record_count_;++i) if (canRecord(records_[i]) &&
            !(body[9]&(1u<<(records_[i].channel-1u)))) {
            ForceFault(Failure::MapInvalid);return true;
        }
        if (state_==State::Discover) {
            transaction_started_=true;transaction_start_=now_ms;Enter(State::Begin,now_ms);
        }
        return true;
    }
    if (!session_ || header.session!=session_) return true;
    if (header.type==Type::Error) {
        if (!Body(frame,2)) return false;
        ForceFault(Failure::PeerFault);return true;
    }
    if (header.type==Type::Heartbeat) {
        if (!Body(frame,8) || get32(body)!=map_hash_ || body[4]!=static_cast<uint8_t>(State::Ready) ||
            body[5] || body[6] || body[7]) return false;
        if (Ready() && (!heartbeat_seen_ || static_cast<int16_t>(header.sequence-last_heartbeat_sequence_)>0)) {
            heartbeat_seen_=true;last_heartbeat_sequence_=header.sequence;last_peer_=now_ms;
        }
        return true;
    }
    if (BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER) {
        if (header.sequence!=request_sequence_) return true;
        if (state_==State::Begin && header.type==Type::BeginAck) {
            if (!Body(frame,8) || get16(body)!=record_count_ || get16(body+2) || get32(body+4)!=map_hash_) return false;
            next_record_=0;Enter(record_count_?State::Mapping:State::Commit,now_ms);return true;
        }
        if (state_==State::Mapping && header.type==Type::MapAck) {
            const uint16_t end=static_cast<uint16_t>(next_record_+((record_count_-next_record_>RecordsPerPacket)?RecordsPerPacket:record_count_-next_record_));
            if (!Body(frame,8) || get16(body)!=end || get16(body+2) || get32(body+4)!=map_hash_) return false;
            next_record_=end;Enter(end==record_count_?State::Commit:State::Mapping,now_ms);return true;
        }
        if (state_==State::Commit && header.type==Type::CommitAck) {
            if (!Body(frame,4) || get32(body)!=map_hash_) return false;
            map_frozen_=true;Enter(State::Activate,now_ms);return true;
        }
        if (state_==State::Activate && header.type==Type::ReadyAck) {
            if (!Body(frame,4) || get32(body)!=map_hash_) return false;
            Enter(State::Ready,now_ms);return true;
        }
        return true;
    }
    if (header.type==Type::Begin) {
        if (!Body(frame,8) || get16(body)>MaxRecords || get16(body+2)) return false;
        const uint16_t count=get16(body);const uint32_t hash=get32(body+4);
        if (map_frozen_ && (count!=record_count_ || hash!=map_hash_)) {ForceFault(Failure::MapChanged);return true;}
        if (state_==State::Discover) {
            if (!map_frozen_) {record_count_=count;map_hash_=hash;}
            received_count_=0;transaction_started_=true;transaction_start_=now_ms;Enter(State::Mapping,now_ms);
        } else if (count!=record_count_ || hash!=map_hash_) {ForceFault(Failure::MapChanged);return true;}
        return Reply(Type::BeginAck,header.sequence,body,8);
    }
    if (header.type==Type::Map) {
        if (frame.length<HeaderBytes+4 || !Body(frame,4u+static_cast<size_t>(body[2])*RecordBytes) || !body[2] || body[2]>RecordsPerPacket || body[3]) return false;
        if (state_==State::Discover) return true;
        const uint16_t start=get16(body),count=body[2];
        if (start>record_count_ || count>record_count_-start) return false;
        Record decoded[RecordsPerPacket]{};
        for (size_t i=0;i<count;++i) if (!DecodeRecord(body+4+i*RecordBytes,decoded[i])) return false;
        if (start<received_count_) {
            if (count>received_count_-start) return false;
            for (size_t i=0;i<count;++i) if (!same(records_[start+i],decoded[i])) {ForceFault(Failure::MapChanged);return true;}
        } else if (start==received_count_) {
            for (size_t i=0;i<count;++i) {
                if (map_frozen_) {
                    if (!same(records_[start+i],decoded[i])) {ForceFault(Failure::MapChanged);return true;}
                } else records_[start+i]=decoded[i];
            }
            received_count_=static_cast<uint16_t>(start+count);
        } else return true;
        uint8_t ack[8]{};put16(ack,static_cast<uint16_t>(start+count));put32(ack+4,map_hash_);
        return Reply(Type::MapAck,header.sequence,ack,sizeof(ack));
    }
    if (header.type==Type::Commit) {
        if (!Body(frame,4) || get32(body)!=map_hash_ || state_==State::Discover) return false;
        if (!ValidateMap()) {ForceFault(Failure::MapInvalid);return true;}
        map_frozen_=true;
        if (state_!=State::Commit && !Ready()) Enter(State::Commit,now_ms);
        return Reply(Type::CommitAck,header.sequence,body,4);
    }
    if (header.type==Type::Activate) {
        if (!Body(frame,4) || get32(body)!=map_hash_ || !map_frozen_ ||
            (state_!=State::Commit && !Ready())) return false;
        if (!Ready()) Enter(State::Ready,now_ms);
        return Reply(Type::ReadyAck,header.sequence,body,4);
    }
    return true;
}

void Engine::Tick(uint32_t now_ms) {
    if (Ready() && now_ms-last_peer_>=PeerTimeoutMs) ForceFault(Failure::HeartbeatTimeout);
    if (transaction_started_ && !Ready() && state_!=State::Fault && now_ms-transaction_start_>=TransactionMs)
        ForceFault(Failure::HandshakeTimeout);
}
bool Engine::PollTx(Frame &out,uint32_t now_ms) {
    if (state_==State::Disabled) return false;
    Tick(now_ms);
    if (!poll_started_) {poll_started_=true;next_tx_=now_ms;}
    if (state_==State::Fault) {
        if (fault_reported_ || !session_) return false;
        uint8_t body[2];put16(body,static_cast<uint16_t>(failure_));fault_reported_=true;
        return EncodeFrame(BuildRole,Type::Error,next_sequence_++,session_,body,sizeof(body),out);
    }
    if (pending_reply_) {out=reply_;pending_reply_=false;return true;}
    if (!reached(now_ms,next_tx_)) return false;
    uint8_t body[64-HeaderBytes]{};
    if (state_==State::Discover) {
        body[0]=static_cast<uint8_t>(BuildRole);body[1]=local_controller_;body[2]=expected_router_controller_;body[3]=bus_mask_;
        put16(body+4,MaxRecords);put64(body+8,boot_id_);put32(body+16,generation_);next_tx_=now_ms+HelloMs;
        return EncodeFrame(BuildRole,Type::Hello,next_sequence_++,attempt_id_,body,20,out);
    }
    if (Ready()) {
        put32(body,map_hash_);body[4]=static_cast<uint8_t>(State::Ready);next_tx_=now_ms+HeartbeatMs;
        return EncodeFrame(BuildRole,Type::Heartbeat,next_sequence_++,session_,body,8,out);
    }
    next_tx_=now_ms+RetryMs;
    if (BuildRole==SRNOS_CAN_ROUTER_LINK_ROUTER) return false;
    if (state_==State::Begin) {
        put16(body,record_count_);put32(body+4,map_hash_);
        return EncodeFrame(BuildRole,Type::Begin,request_sequence_,session_,body,8,out);
    }
    if (state_==State::Mapping) {
        const size_t left=record_count_-next_record_,count=left>RecordsPerPacket?RecordsPerPacket:left;
        put16(body,next_record_);body[2]=static_cast<uint8_t>(count);
        for (size_t i=0;i<count;++i) if (!EncodeRecord(records_[next_record_+i],body+4+i*RecordBytes)) {ForceFault(Failure::MapInvalid);return false;}
        return EncodeFrame(BuildRole,Type::Map,request_sequence_,session_,body,4+count*RecordBytes,out);
    }
    put32(body,map_hash_);
    return EncodeFrame(BuildRole,state_==State::Commit?Type::Commit:Type::Activate,request_sequence_,session_,body,4,out);
}
uint32_t Engine::NextWaitMs(uint32_t now_ms) const {
    if (state_==State::Disabled || (state_==State::Fault && (fault_reported_ || !session_))) return UINT32_MAX;
    if (!poll_started_ || pending_reply_ || state_==State::Fault) return 0;
    uint32_t wait=waitUntil(now_ms,next_tx_);
    if (Ready()) {
        const uint32_t deadline=waitUntil(now_ms,last_peer_+PeerTimeoutMs);if (deadline<wait) wait=deadline;
    } else if (transaction_started_) {
        const uint32_t deadline=waitUntil(now_ms,transaction_start_+TransactionMs);if (deadline<wait) wait=deadline;
    }
    return wait;
}
} // namespace SRNOS::CAN::RouterLink
