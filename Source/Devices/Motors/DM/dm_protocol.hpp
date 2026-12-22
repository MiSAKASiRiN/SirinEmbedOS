#pragma once

#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include "SirinEmbedOS/Core/Endian.hpp"

namespace SRNOS::Devices::Detail::DMProtocol {
constexpr uint8_t read = 0x33, write = 0x55, save = 0xaa, status = 0xcc;

constexpr bool knownRegister(uint8_t rid) {
    return rid <= 0x24 || (rid >= 0x32 && rid <= 0x37) || rid == 0x50 || rid == 0x51;
}

// A normal position LSB can be a command byte. Also check the address
// and RID before treating the frame as a management reply.
inline bool parameterReply(const SRNOS_CANFrame &f) {
    const auto &d = f.data;
    return d[1] <= 7 && knownRegister(d[3]) &&
           (d[2] == read || d[2] == write || d[2] == save);
}

inline SRNOS_CANFrame request(uint16_t id, uint8_t command, uint8_t rid) {
    SRNOS_CANFrame f{};
    f.id = 0x7ff;
    f.dlc = 8;
    (void)Endian::storeLE16(f.data, 0, id);
    f.data[2] = command;
    f.data[3] = rid;
    return f;
}
} // namespace SRNOS::Devices::Detail::DMProtocol
