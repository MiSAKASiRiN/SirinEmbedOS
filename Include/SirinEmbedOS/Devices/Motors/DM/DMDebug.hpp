#pragma once

#include "SirinEmbedOS/Config.h"
#if SRNOS_CAN_DEBUG
#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include "SirinEmbedOS/Kernel/Thread.h"

namespace SRNOS::Devices::DMDebug {

// Wire RIDs. ControlMode values (1..4) are NOT the zero-based DMMode enum.
enum class Register : uint8_t {
    UnderVoltage = 0, TorqueConstant = 1, OverTemperature = 2, OverCurrent = 3,
    Acceleration = 4, Deceleration = 5, MaxSpeed = 6,
    FeedbackId = 7, MotorId = 8, Timeout = 9, ControlMode = 10,
    Damping = 11, Inertia = 12, HardwareVersion = 13, SoftwareVersion = 14,
    SerialNumber = 15, PolePairs = 16, Resistance = 17, Inductance = 18,
    Flux = 19, GearRatio = 20, PMax = 21, VMax = 22, TMax = 23,
    CurrentBandwidth = 24, SpeedKp = 25, SpeedKi = 26, PositionKp = 27,
    PositionKi = 28, OverVoltage = 29, GearEfficiency = 30, SpeedDamping = 31,
    SpeedBandwidth = 32, CurrentBoost = 33, SpeedBoost = 34,
    CanBitrate = 35, SubVersion = 36, UOffset = 50, VOffset = 51,
    K1 = 52, K2 = 53, MotorOffset = 54, Direction = 55,
    MotorPosition = 80, OutputPosition = 81
};

enum class FlashFormat : uint8_t { SdkAA00, ManualAA01 };
inline constexpr uint16_t any_sid = 0xffff;
inline constexpr size_t max_replies = 4;

struct Reply {
    uint32_t rx_ms{};
    uint16_t sid{};
    uint8_t dlc{};
    uint8_t data[8]{};
    // Return false without modifying value on type mismatch or invalid data.
    bool getUInt(uint32_t &value) const;
    bool getFloat(float &value) const;
};

struct Replies {
    Reply frames[max_replies]{};
    uint8_t count{};
    bool overflow{};
};

struct ScanEntry {
    uint16_t id{};
    uint8_t completed_rounds{};
    // Keep the fullest individual window of each kind. Repeated rounds do
    // not inflate the number of replies to a single request.
    Replies identity{}; // Full ESC_ID readback. A status nibble alone cannot confirm an ID.
    Replies status{};   // 0xCC candidates; restricted to observed SIDs when confirmed.
    bool confirmed() const { return identity.count != 0; }
    bool multipleReplies() const { return identity.count > 1 || status.count > 1; }
};

// One synchronous call in a managed application task, scheduler running, local
// Classic CAN only. Never call from a control loop, RX callback or halted debugger.
// No registration, heap, worker, implicit motor command or automatic persistence.
// Caller owns the outputs. A single request returns SRNOS_TIMEOUT for no reply,
// SRNOS_BUSY for a concurrent session, SRNOS_RESOURCE for queue rejection.
// An interrupted wait cannot recall a submitted frame. Writes and saves are
// single-shot: isolate the target, disable its drive and stop periodic commands.
// A save reply alone cannot prove retention. Power-cycle and re-read to verify.
SRNOS_Result readParameter(SRNOS_CANChannel channel, uint16_t id, Register reg,
                           Replies &out, uint16_t wait_ms = 40);
SRNOS_Result writeUInt(SRNOS_CANChannel channel, uint16_t id, Register reg, uint32_t value,
                       Replies &out, uint16_t wait_ms = 40);
SRNOS_Result writeFloat(SRNOS_CANChannel channel, uint16_t id, Register reg, float value,
                        Replies &out, uint16_t wait_ms = 40);
SRNOS_Result saveToFlash(SRNOS_CANChannel channel, uint16_t id, FlashFormat format,
                         Replies &out, uint16_t wait_ms = 100);
// Only the low ID nibble is present in status frames. Treat matches as candidates.
SRNOS_Result pollStatus(SRNOS_CANChannel channel, uint16_t id, Replies &out,
                        uint16_t wait_ms = 40, uint16_t feedback_sid = any_sid);

// Inclusive range. Supply at least last-first+1 entries, indexed by id-first.
// OK means the scan finished, including silent IDs. Two waits per ID per round.
SRNOS_Result scan(SRNOS_CANChannel channel, uint16_t first, uint16_t last,
                  ScanEntry *out, size_t capacity, uint8_t rounds = 3, uint16_t wait_ms = 40);

} // namespace SRNOS::Devices::DMDebug
#endif
