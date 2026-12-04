#ifndef SRNOS_CAN_LINK_PROTOCOL_HPP
#define SRNOS_CAN_LINK_PROTOCOL_HPP
#include "SirinEmbedOS/IO/CAN/Link.h"
#include "SirinEmbedOS/IO/CAN/FD/CANFD.h"
#include "SirinEmbedOS/IO/CAN/Router/Descriptor.h"
#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include <cstddef>
#include <cstdint>
namespace SRNOS::CAN::Link {
constexpr size_t MaxRecords = 64, HeaderBytes = 12, RecordBytes = 16;
constexpr uint16_t MasterId = 0x620, RouterId = 0x621;
constexpr uint8_t Version = 5;
constexpr uint8_t StreamKindINS = 1;
constexpr uint8_t PacketKindVT03 = 1;
using Frame = SRNOS_CANFDFrame;
enum class RecordKind : uint8_t { Business = 0, Stop = 1, Stream = 2, Packet = 3 };
/* Startup-only request for a fixed Router input. Stream records use channel 0;
 * their entity is a nonzero manifest identity, not a physical CAN channel. */
struct StreamDescriptor {
    uint8_t kind;
    uint16_t period_ms;
};
/* One frozen duplex protocol endpoint, addressed by Router physical UART ID.
 * It is deliberately not a CAN channel or a general UART byte-stream tunnel. */
struct PacketDescriptor {
    uint8_t kind, port, flags;
};
struct Record {
    uint8_t channel, entity;
    RecordKind kind;
    union {
        SRNOS_CANRouteDescriptor route;
        SRNOS_CANFrame stop;
        StreamDescriptor stream;
        PacketDescriptor packet;
    };
};
static_assert(sizeof(Record) == 20, "Link records must retain the fixed RAM budget");
enum class Type : uint8_t {
    Hello = 1,
    Capabilities = 2,
    Begin = 3,
    BeginAck = 4,
    Map = 5,
    MapAck = 6,
    Commit = 7,
    CommitAck = 8,
    Activate = 9,
    ReadyAck = 10,
    Heartbeat = 11,
    Error = 12,
    Data = 32,
    Event = 33,
    EventAck = 34,
    EventReject = 35,
    TimeRequest = 40,
    TimeResponse = 41,
    AppliedReceipt = 42,
    StreamFirst = 48,
    StreamSecond = 49,
    Packet = 50,
    DeviceState = 56,
    DeviceAck = 57,
    DeviceReset = 58
};
struct Header {
    Type type;
    uint16_t sequence;
    uint64_t session;
};
enum class State : uint8_t { Disabled, Discover, Begin, Mapping, Commit, Activate, Ready, Fault };
enum class Failure : uint16_t {
    None,
    InvalidConfig,
    PeerMismatch,
    MapInvalid,
    MapChanged,
    HandshakeTimeout,
    HeartbeatTimeout,
    PeerRestart,
    PeerFault,
    QueueOverflow,
    BackendError
};
/* Explicit LE; zero padding. DecodeHeader validates the envelope only.
 * Runtime validates the full business/stream/time body before side effects. */
bool EncodeFrame(Type type, uint16_t sequence, uint64_t session, const uint8_t *body, size_t size,
                 Frame &out);
bool DecodeHeader(const Frame &frame, Header &out);
bool EncodeRecord(const Record &record, uint8_t out[RecordBytes]);
uint32_t HashRecords(const Record *records, size_t count);
class Engine {
  public:
    bool Initialize(uint8_t local_controller, uint8_t expected_router_controller, uint64_t boot_id,
                    const Record *records, size_t count);
    /* Owner first stops outputs and clears old session queues, then calls
     * Restart after its recovery backoff. attempt_id must be nonzero and unique
     * across this boot. Manifest, immutable boot identity, and peer generation
     * high-water marks survive; no allocation or repeated registration. */
    bool CanRestart() const;
    bool Restart(uint64_t attempt_id, uint32_t now_ms);
    /* true: consumed control. false: runtime data/stream/time or malformed envelope. */
    bool OnFrame(const Frame &frame, uint32_t now_ms);
    /* Advance deadlines without consuming an outgoing packet. Runtime must
     * call even while the physical TX queue is full; single-owner context. */
    void Tick(uint32_t now_ms);
    /* At most one control packet, automatic retry if physical enqueue fails.
     * Owner must not retain stale packets across session/state changes. */
    bool PollTx(Frame &out, uint32_t now_ms);
    void ForceFault(Failure reason);
    State GetState() const {
        return state_;
    }
    Failure GetFailure() const {
        return failure_;
    }
    bool Ready() const {
        return state_ == State::Ready;
    }
    uint64_t Session() const {
        return session_;
    }
    uint32_t MapHash() const {
        return map_hash_;
    }
    const Record *Records() const {
        return records_;
    }
    size_t RecordCount() const {
        return record_count_;
    }
    uint64_t BootId() const {
        return boot_id_;
    }
  private:
    void Enter(State state, uint32_t now_ms);
    bool SetPeer(uint64_t attempt_id, uint64_t boot_id, uint32_t generation, uint32_t now_ms);
    bool Body(const Frame &frame, size_t size) const;
    uint8_t local_controller_{}, expected_router_controller_{};
    State state_{State::Disabled};
    Failure failure_{Failure::None};
    uint64_t boot_id_{}, attempt_id_{}, peer_boot_{}, peer_attempt_{}, retired_peer_boot_{}, session_{};
    uint32_t generation_{}, peer_generation_{};
    uint32_t map_hash_{}, transaction_start_{}, next_tx_{}, last_peer_{};
    uint16_t record_count_{}, next_record_{}, next_sequence_{}, request_sequence_{};
    uint16_t last_heartbeat_sequence_{};
    bool transaction_started_{}, fault_reported_{}, heartbeat_seen_{}, poll_started_{};
    Record records_[MaxRecords]{};
};
} // namespace SRNOS::CAN::Link
#endif
