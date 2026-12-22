#include "SirinEmbedOS/Devices/Motors/DM/DMDebug.hpp"

#if SRNOS_CAN_DEBUG
#include "dm_protocol.hpp"
#include "../../state_guard.hpp"
#include "IO/CAN/Router/can_router_core_internal.h"
#include <cmath>
#include <cstring>

namespace SRNOS::Devices::DMDebug {
namespace {
namespace Wire = Detail::DMProtocol;
constexpr uint8_t rid(Register reg) { return static_cast<uint8_t>(reg); }
constexpr bool integer(uint8_t r) {
    return (r >= 7 && r <= 10) || (r >= 13 && r <= 16) || r == 35 || r == 36;
}

bool validUInt(Register reg, uint32_t v) {
    switch (reg) {
        case Register::FeedbackId:
        case Register::MotorId: return v <= 0x7ff;
        case Register::ControlMode: return v >= 1 && v <= 4;
        case Register::Timeout: return true;
        case Register::CanBitrate: return v <= 4;
        default: return false;
    }
}

bool validFloat(Register reg, float v) {
    if (!std::isfinite(v)) return false;
    switch (reg) {
        case Register::UnderVoltage: return v > 10;
        case Register::OverTemperature: return v >= 80 && v < 200;
        case Register::OverCurrent: return v > 0 && v < 1;
        case Register::Deceleration: return v < 0;
        case Register::TorqueConstant:
        case Register::SpeedKp:
        case Register::SpeedKi:
        case Register::PositionKp:
        case Register::PositionKi: return v >= 0;
        case Register::Acceleration:
        case Register::MaxSpeed:
        case Register::PMax:
        case Register::VMax:
        case Register::TMax:
        case Register::OverVoltage: return v > 0;
        case Register::CurrentBandwidth:
        case Register::CurrentBoost: return v >= 100 && v <= 10000;
        case Register::GearEfficiency: return v > 0 && v <= 1;
        case Register::SpeedDamping: return v >= 1 && v <= 30;
        case Register::SpeedBandwidth: return v > 0 && v < 500;
        case Register::SpeedBoost: return v > 0 && v <= 10000;
        default: return false;
    }
}

uint32_t payload(const uint8_t (&data)[8]) {
    uint32_t bits{};
    (void)Endian::loadLE32(data, 4, bits);
    return bits;
}

bool asFloat(uint32_t bits, float &out) {
    static_assert(sizeof(float) == sizeof(bits));
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    if (!std::isfinite(value)) return false;
    out = value;
    return true;
}

struct Window {
    SRNOS_CANFrame request{};
    uint32_t start_ms{};
    uint16_t wait_ms{}, sid{any_sid};
    const Replies *identities{};
    Replies *out{};

    bool matches(const SRNOS_CANFrame &f) const {
        if (f.flags || f.id > 0x7ff || (sid != any_sid && sid != f.id)) return false;
        const auto &q = request.data;
        const auto &d = f.data;
        if (q[2] == Wire::status) {
            if (f.dlc != 8 || Wire::parameterReply(f) || (d[0] & 15) != (q[0] & 15)) return false;
            if (!identities || !identities->count) return true;
            for (unsigned i = 0; i < identities->count; ++i)
                if (identities->frames[i].sid == f.id) return true;
            return false;
        }
        if (f.dlc != 8 && !(q[2] == Wire::save && f.dlc == 4)) return false;
        if (d[2] != q[2]) return false;
        const bool same_id = d[0] == q[0] && d[1] == q[1];
        // The save response carries a success byte, not a RID or a copy of
        // the AA 00 request. Do not treat an echoed request as success.
        if (q[2] == Wire::save) return same_id && d[3] == 1;
        if (d[3] != q[3]) return false;
        if (q[2] == Wire::write) {
            // Changing ESC_ID may take effect before the drive echoes the write.
            const bool new_id = q[3] == rid(Register::MotorId) && d[0] == q[4] && d[1] == q[5];
            return (same_id || new_id) && payload(d) == payload(q);
        }
        if (!same_id) return false;
        if (q[3] == rid(Register::MotorId)) return payload(d) == (q[0] | uint32_t(q[1]) << 8);
        if (q[3] == rid(Register::FeedbackId)) return payload(d) <= 0x7ff;
        // Filter NaN/Inf by exponent bits without floating-point work in the RX critical section.
        return integer(q[3]) || (payload(d) & 0x7f800000u) != 0x7f800000u;
    }

    static void receive(void *user, const SRNOS_CANFrame *frame, uint32_t now) {
        auto &w = *static_cast<Window *>(user);
        if (!w.out || now - w.start_ms >= w.wait_ms || !w.matches(*frame)) return;
        auto &out = *w.out;
        if (out.count == max_replies) {
            out.overflow = true;
            return;
        }
        auto &reply = out.frames[out.count++];
        reply.rx_ms = now;
        reply.sid = static_cast<uint16_t>(frame->id);
        reply.dlc = frame->dlc;
        std::memcpy(reply.data, frame->data, frame->dlc);
    }
};

// Keep the same exclusive tap across all windows of one scan. Neither the
// session nor the caller's result buffers are reachable after destruction.
class Session {
public:
    explicit Session(SRNOS_CANChannel ch) : tap_{ch, Window::receive, &window_} {}
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;
    ~Session() { if (attached_) SRNOS_CANRouterCoreEndDebugTap(&tap_); }

    SRNOS_Result begin() {
        if (__get_IPSR() || __get_BASEPRI() || __get_PRIMASK()) return SRNOS_CONTEXT;
        SRNOS_ThreadInfo info{};
        if (SRNOS_ThreadGetInfo(SRNOS_ThreadGetCurrent(), &info) != SRNOS_OK || info.system_owned)
            return SRNOS_CONTEXT;
        if (info.stop_requested) return SRNOS_STOP_REQUESTED;
        const int rc = SRNOS_CANRouterCoreBeginDebugTap(&tap_);
        if (rc) return rc == -2 ? SRNOS_BUSY : SRNOS_INVALID;
        attached_ = true;
        return SRNOS_OK;
    }

    SRNOS_Result exchange(const SRNOS_CANFrame &frame, Replies &out, uint16_t wait_ms,
                          uint16_t sid = any_sid, const Replies *identities = nullptr) {
        if (SRNOS_ThreadShouldStop()) return SRNOS_STOP_REQUESTED;
        const uint32_t start = SRNOS_TimeMs();
        {
            Detail::StateGuard guard;
            window_ = {frame, start, wait_ms, sid, identities, &out};
        }
        // TTL bounds software admission delay. Never resubmit a write or save
        // when the response is late or the waiting task is stopped.
        const int rc = SRNOS_CANRouterPostOneshot(tap_.channel, &frame, 0, wait_ms < 10 ? wait_ms : 10);
        const auto result = rc ? SRNOS_RESOURCE : SRNOS_Delay(wait_ms);
        {
            Detail::StateGuard guard;
            window_.out = nullptr;
        }
        if (result != SRNOS_OK) return result;
        return out.count ? SRNOS_OK : SRNOS_TIMEOUT;
    }

private:
    Window window_{};
    const SRNOS_CANDebugTap tap_;
    bool attached_{};
};

SRNOS_Result single(uint16_t id, SRNOS_CANChannel ch, const SRNOS_CANFrame &frame,
                    Replies &out, uint16_t wait_ms, uint16_t sid = any_sid) {
    out = {};
    if (id > 0x7ff || !wait_ms || (sid != any_sid && sid > 0x7ff)) return SRNOS_INVALID;
    Session session(ch);
    const auto result = session.begin();
    return result == SRNOS_OK ? session.exchange(frame, out, wait_ms, sid) : result;
}
} // namespace

bool Reply::getUInt(uint32_t &value) const {
    if (dlc != 8 || data[1] > 7 || (data[2] != Wire::write && data[2] != Wire::read) ||
        !integer(data[3])) return false;
    value = payload(data);
    return true;
}

bool Reply::getFloat(float &value) const {
    if (dlc != 8 || data[1] > 7 || (data[2] != Wire::write && data[2] != Wire::read) ||
        !Wire::knownRegister(data[3]) || integer(data[3])) return false;
    return asFloat(payload(data), value);
}

SRNOS_Result readParameter(SRNOS_CANChannel ch, uint16_t id, Register reg, Replies &out, uint16_t wait_ms) {
    if (!Wire::knownRegister(rid(reg))) { out = {}; return SRNOS_INVALID; }
    return single(id, ch, Wire::request(id, Wire::read, rid(reg)), out, wait_ms);
}

SRNOS_Result writeUInt(SRNOS_CANChannel ch, uint16_t id, Register reg, uint32_t value,
                       Replies &out, uint16_t wait_ms) {
    if (!validUInt(reg, value)) { out = {}; return SRNOS_INVALID; }
    auto frame = Wire::request(id, Wire::write, rid(reg));
    (void)Endian::storeLE32(frame.data, 4, value);
    return single(id, ch, frame, out, wait_ms);
}

SRNOS_Result writeFloat(SRNOS_CANChannel ch, uint16_t id, Register reg, float value,
                        Replies &out, uint16_t wait_ms) {
    if (!validFloat(reg, value)) { out = {}; return SRNOS_INVALID; }
    auto frame = Wire::request(id, Wire::write, rid(reg));
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    (void)Endian::storeLE32(frame.data, 4, bits);
    return single(id, ch, frame, out, wait_ms);
}

SRNOS_Result saveToFlash(SRNOS_CANChannel ch, uint16_t id, FlashFormat format,
                         Replies &out, uint16_t wait_ms) {
    if (format > FlashFormat::ManualAA01) { out = {}; return SRNOS_INVALID; }
    auto frame = Wire::request(id, Wire::save, format == FlashFormat::ManualAA01 ? 1 : 0);
    if (format == FlashFormat::ManualAA01) frame.dlc = 4;
    return single(id, ch, frame, out, wait_ms);
}

SRNOS_Result pollStatus(SRNOS_CANChannel ch, uint16_t id, Replies &out,
                        uint16_t wait_ms, uint16_t sid) {
    return single(id, ch, Wire::request(id, Wire::status, 0), out, wait_ms, sid);
}

SRNOS_Result scan(SRNOS_CANChannel ch, uint16_t first, uint16_t last, ScanEntry *out,
                  size_t capacity, uint8_t rounds, uint16_t wait_ms) {
    if (!out || first > last || last > 0x7ff || capacity < size_t(last - first + 1) ||
        !rounds || !wait_ms) return SRNOS_INVALID;
    Session session(ch);
    const auto result = session.begin();
    if (result != SRNOS_OK) return result;
    for (unsigned id = first; id <= last; ++id) {
        auto &entry = out[id - first];
        entry = {};
        entry.id = static_cast<uint16_t>(id);
    }
    for (unsigned round = 0; round < rounds; ++round) {
        for (unsigned id = first; id <= last; ++id) {
            auto &entry = out[id - first];
            Replies replies{};
            const auto read = Wire::request(entry.id, Wire::read, rid(Register::MotorId));
            auto rc = session.exchange(read, replies, wait_ms);
            if (rc != SRNOS_OK && rc != SRNOS_TIMEOUT) return rc;
            if (replies.count && !entry.confirmed()) entry.status = {}; // discard unverified candidates
            if (replies.count >= entry.identity.count && !entry.identity.overflow) entry.identity = replies;
            replies = {};
            const auto query = Wire::request(entry.id, Wire::status, 0);
            rc = session.exchange(query, replies, wait_ms, any_sid, &entry.identity);
            if (rc != SRNOS_OK && rc != SRNOS_TIMEOUT) return rc;
            if (replies.count >= entry.status.count && !entry.status.overflow) entry.status = replies;
            ++entry.completed_rounds;
        }
    }
    return SRNOS_OK;
}
} // namespace SRNOS::Devices::DMDebug
#endif
