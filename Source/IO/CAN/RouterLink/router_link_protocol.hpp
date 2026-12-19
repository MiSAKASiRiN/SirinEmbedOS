#ifndef SRNOS_CAN_ROUTER_LINK_PROTOCOL_HPP
#define SRNOS_CAN_ROUTER_LINK_PROTOCOL_HPP
#include "SirinEmbedOS/Config.h"
#include "SirinEmbedOS/IO/CAN/RouterLink.h"
#include "SirinEmbedOS/IO/CAN/FD/CANFD.h"
#include "SirinEmbedOS/IO/CAN/Router/Descriptor.h"
#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include <cstddef>
#include <cstdint>
namespace SRNOS::CAN::RouterLink {
constexpr auto BuildRole = static_cast<SRNOS_CANRouterLinkRole>(SRNOS_CAN_ROUTER_LINK_ROLE);
static_assert(SRNOS_CAN_ROUTER_LINK_ROLE_MASTER == SRNOS_CAN_ROUTER_LINK_MASTER &&
              SRNOS_CAN_ROUTER_LINK_ROLE_ROUTER == SRNOS_CAN_ROUTER_LINK_ROUTER &&
              SRNOS_CAN_ROUTER_LINK_ROLE_OFF == SRNOS_CAN_ROUTER_LINK_DISABLED);
static_assert(BuildRole == SRNOS_CAN_ROUTER_LINK_MASTER || BuildRole == SRNOS_CAN_ROUTER_LINK_ROUTER);
constexpr size_t MaxRecords = 64, HeaderBytes = 12, RecordBytes = 16;
constexpr uint16_t MasterId = 0x620, RouterId = 0x621;
constexpr uint8_t Version = 5;
constexpr uint8_t StreamKindINS = 1;
constexpr uint8_t PacketKindVT03 = 1;
using Frame = SRNOS_CANFDFrame;
enum class RecordKind : uint8_t { Business=0, Stop=1, Stream=2, Packet=3 };
/* Startup-only request for a fixed Router input. Stream records use channel 0;
 * their entity is a nonzero manifest identity, not a physical CAN channel. */
struct StreamDescriptor { uint8_t kind; uint16_t period_ms; };
/* One frozen duplex protocol endpoint, addressed by Router physical UART ID.
 * It is deliberately not a CAN channel or a general UART byte-stream tunnel. */
struct PacketDescriptor { uint8_t kind, port, flags; };
struct Record {
    uint8_t channel, entity;
    RecordKind kind;
    union { SRNOS_CANRouteDescriptor route; SRNOS_CANFrame stop; StreamDescriptor stream; PacketDescriptor packet; };
};
static_assert(sizeof(Record)==20, "RouterLink records must retain the fixed RAM budget");
enum class Type : uint8_t {
    Hello=1, Capabilities=2, Begin=3, BeginAck=4, Map=5, MapAck=6,
    Commit=7, CommitAck=8, Activate=9, ReadyAck=10, Heartbeat=11, Error=12,
    Data=32, Event=33, EventAck=34, EventReject=35,
    TimeRequest=40, TimeResponse=41, AppliedReceipt=42,
    StreamFirst=48, StreamSecond=49, Packet=50,
    DeviceState=56, DeviceAck=57, DeviceReset=58
};
struct Header { Type type; uint16_t sequence; uint64_t session; };
enum class State : uint8_t { Disabled, Discover, Begin, Mapping, Commit, Activate, Ready, Fault };
enum class Failure : uint16_t {
    None, InvalidConfig, PeerMismatch, MapInvalid, MapChanged, HandshakeTimeout,
    HeartbeatTimeout, PeerRestart, PeerFault, QueueOverflow, BackendError
};
/* Explicit LE; zero padding. DecodeHeader validates the envelope only.
 * Runtime validates the full business/stream/time body before side effects. */
bool EncodeFrame(SRNOS_CANRouterLinkRole sender, Type type, uint16_t sequence,
                 uint64_t session, const uint8_t *body, size_t size, Frame &out);
bool DecodeHeader(const Frame &frame, Header &out);
bool EncodeRecord(const Record &record, uint8_t out[RecordBytes]);
bool DecodeRecord(const uint8_t in[RecordBytes], Record &out);
uint32_t HashRecords(const Record *records, size_t count);
/* Complete Router map only, once before publication; no registration mutation. */
using ValidateMapFn = bool (*)(const Record *records, size_t count, void *user);
class Engine {
public:
    /* bus_mask bit0..3 = exportable local CAN1..4. Master records are copied;
     * Router supplies nullptr/0. No allocation, I/O, or runtime registration. */
    bool Initialize(SRNOS_CANRouterLinkRole role, uint8_t local_controller,
                    uint8_t expected_router_controller, uint64_t boot_id,
                    uint8_t bus_mask, const Record *records, size_t count,
                    ValidateMapFn validate=nullptr, void *user=nullptr);
    /* Owner first stops outputs and clears old session queues, then calls
     * Restart after its recovery backoff. attempt_id must be nonzero and unique
     * across this boot. Manifest, immutable boot identity, and peer generation
     * high-water marks survive; no allocation or repeated registration. */
    bool CanRestart() const;
    bool Restart(uint64_t attempt_id, uint32_t now_ms);
    /* true: consumed control. false: runtime data/stream/time or malformed envelope. */
    bool OnFrame(const Frame &frame, uint32_t now_ms);
    bool OnDecodedFrame(const Frame &frame, const Header &header, uint32_t now_ms);
    /* Advance deadlines without consuming an outgoing packet. Runtime must
     * call even while the physical TX queue is full; single-owner context. */
    void Tick(uint32_t now_ms);
    /* At most one control packet, automatic retry if physical enqueue fails.
     * Owner must not retain stale packets across session/state changes. */
    bool PollTx(Frame &out, uint32_t now_ms);
    uint32_t NextWaitMs(uint32_t now_ms) const;
    void ForceFault(Failure reason);
    State GetState() const { return state_; }
    Failure GetFailure() const { return failure_; }
    bool Ready() const { return state_==State::Ready; }
    uint64_t Session() const { return session_; }
    uint32_t MapHash() const { return map_hash_; }
    const Record *Records() const { return BuildRole==SRNOS_CAN_ROUTER_LINK_MASTER || map_frozen_ ? records_ : nullptr; }
    size_t RecordCount() const { return Records() ? record_count_ : 0u; }
    uint64_t BootId() const { return boot_id_; }
    uint64_t AttemptId() const { return attempt_id_; }
    uint32_t AttemptGeneration() const { return generation_; }
    /* Last observed peer identity, retained even while its session is closed. */
    uint64_t PeerBootId() const { return peer_boot_; }
    uint64_t PeerAttemptId() const { return peer_attempt_; }
    uint32_t PeerGeneration() const { return peer_generation_; }
private:
    void Enter(State state, uint32_t now_ms);
    bool Reply(Type type, uint16_t sequence, const uint8_t *body, size_t size);
    bool ValidateMap() const;
    bool SetPeer(uint64_t attempt_id, uint64_t boot_id, uint32_t generation, uint32_t now_ms);
    bool Body(const Frame &frame, size_t size) const;
    uint8_t local_controller_{}, expected_router_controller_{}, bus_mask_{};
    State state_{State::Disabled};
    Failure failure_{Failure::None};
    uint64_t boot_id_{}, attempt_id_{}, peer_boot_{}, peer_attempt_{}, retired_peer_boot_{}, session_{};
    uint32_t generation_{}, peer_generation_{};
    uint32_t map_hash_{}, transaction_start_{}, next_tx_{}, last_peer_{};
    uint16_t record_count_{}, received_count_{}, next_record_{}, next_sequence_{}, request_sequence_{};
    uint16_t last_heartbeat_sequence_{};
    bool transaction_started_{}, map_frozen_{}, pending_reply_{}, fault_reported_{}, heartbeat_seen_{}, poll_started_{};
    ValidateMapFn validate_{};
    void *validate_user_{};
    Frame reply_{};
    Record records_[MaxRecords]{};
};
} // namespace SRNOS::CAN::RouterLink
#endif
