#pragma once
#include "SirinEmbedOS/Services/RobotHealth.h"

namespace SRNOS::Robot {
inline uint32_t Age(uint32_t now, uint32_t rx, bool seen) {
    if (!seen) return UINT32_MAX;
    return int32_t(now - rx) < 0 ? 0 : now - rx;
}
inline void Device(unsigned slot, uint32_t now, bool online, bool seen, uint32_t rx,
                   unsigned flags = 0, uint16_t code = 0) {
    const auto presence = online ? SRNOS_ROBOT_ONLINE : seen ? SRNOS_ROBOT_OFFLINE : SRNOS_ROBOT_UNSEEN;
    SRNOS_RobotDevice d{uint8_t(presence), uint8_t(online ? flags : 0), uint16_t(online ? code : 0),
                        Age(now, rx, seen || online)};
    SRNOS_RobotReportDevice(slot, now, &d);
}
inline void Status(unsigned slot, uint32_t now, SRNOS_RobotPresence status, unsigned flags = 0) {
    const SRNOS_RobotDevice d{uint8_t(status),uint8_t(flags),0,UINT32_MAX};
    SRNOS_RobotReportDevice(slot, now, &d);
}
template<class Feedback>
inline void Motor(unsigned slot, uint32_t now, const Feedback &f, uint32_t fresh_ms) {
    const bool fresh = Age(now, f.last_rx_ms, f.online) <= fresh_ms;
    Device(slot, now, f.online, f.last_rx_ms != 0, f.last_rx_ms,
        SRNOS_ROBOT_DRIVE_KNOWN | SRNOS_ROBOT_FRESH_KNOWN | (fresh ? SRNOS_ROBOT_FRESH : 0) |
        (f.drive_status == 1 ? SRNOS_ROBOT_DRIVE_ON : 0) | (f.drive_status > 1 ? SRNOS_ROBOT_FAULT : 0),
        f.drive_status);
}
inline uint8_t Gate(bool ok) { return ok ? SRNOS_ROBOT_PASS : SRNOS_ROBOT_FAIL; }
inline void Set(SRNOS_RobotDomain &d, unsigned bit, bool value) {
    d.known |= bit;
    d.state = uint8_t((d.state & ~bit) | (value ? bit : 0u));
}
}
