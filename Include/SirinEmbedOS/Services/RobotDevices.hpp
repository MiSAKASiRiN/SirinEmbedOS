#pragma once
#include "SirinEmbedOS/Services/RobotHealth.hpp"
#include "SirinEmbedOS/Services/Input.h"
#include "SirinEmbedOS/Services/Referee/referee.h"
#include "SirinEmbedOS/Devices/OMXBatV2/OMXBatV2.hpp"

namespace SRNOS::Robot {
inline void Receiver(unsigned slot, const char *name, uint32_t now, uint32_t fresh_ms) {
    SRNOS_InputSnapshot s{};
    if (SRNOS_InputReadSnapshot(SRNOS_InputFind(name), &s) != SRNOS_INPUT_OK) {
        Status(slot, now, SRNOS_ROBOT_UNKNOWN);
        return;
    }
    // Freshness here is the frame age. Individual channel checks belong to the application.
    const unsigned flags = SRNOS_ROBOT_FRESH_KNOWN | SRNOS_ROBOT_VALID_KNOWN |
        (Age(now, s.received_ms, s.seen) <= fresh_ms ? SRNOS_ROBOT_FRESH : 0) |
        ((s.flags & (SRNOS_INPUT_FRAME_LOST | SRNOS_INPUT_FAILSAFE)) ? 0 : SRNOS_ROBOT_VALID);
    Device(slot, now, s.online, s.seen, s.received_ms, flags, s.flags);
}
inline void Battery(unsigned slot, uint32_t now, const Devices::OMXBatV2State &s) {
    Device(slot, now, s.online, s.rx_count != 0, s.last_rx_ms,
           (s.power_status == Devices::OMXBatV2PowerStatus::Fail ? SRNOS_ROBOT_FAULT : 0) |
           SRNOS_ROBOT_VALID_KNOWN | (s.output_voltage_valid ? SRNOS_ROBOT_VALID : 0),
           uint16_t(s.power_status));
}
inline void Referee(unsigned slot, uint32_t now) {
    // One referee source. No other message is allowed to refresh 0x0201.
    static uint32_t last;
    static bool seen;
    uint8_t raw[sizeof(SRNOS_RefereeRobotState2027)];
    const bool online = SRNOS_RefereeReadStamped(SRNOS_REFEREE_CMD_ROBOT_STATE,raw,sizeof(raw),&last) != 0;
    seen |= online;
    Device(slot, now, online, seen, last);
}
}
