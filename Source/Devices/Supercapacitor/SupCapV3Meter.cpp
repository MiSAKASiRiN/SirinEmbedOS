#include "SirinEmbedOS/Devices/Supercapacitor/SupCapV3Meter.hpp"
#include "SirinEmbedOS/Core/Endian.hpp"
#include "SirinEmbedOS/Kernel/Thread.h"
#include "IO/CAN/can_channel_internal.h"
#include "IO/CAN/RouterLink/router_link_internal.h"
#include "../state_guard.hpp"

namespace SRNOS::Devices {

bool SupCapV3Meter::onRxFeedback(const SRNOS_CANFDFrame& frame, uint32_t now_ms) {
    if (frame.id != status_id || frame.length != 16u ||
        (frame.flags & ~SRNOS_CANFD_FRAME_FLAG_ESI) != SRNOS_CANFD_FRAME_FLAG_BRS) return false;

    const uint32_t received_us = uint32_t(SRNOS_TimeUs());
    const Memory::ByteSpan data(frame.data);
    uint16_t words[7]{};
    for (unsigned i = 0; i < 7; ++i) {
        if (!Endian::loadLE16(data, 2u * i, words[i])) return false;
    }
    if (words[6] > 4095u) return false;

    SupCapV3MeterState next{};
    next.invalid_mask = frame.data[14] & 0x3fu;
    next.iwls_estimate = (frame.data[14] & 0x40u) != 0;
    next.default_calibration = (frame.data[14] & 0x80u) != 0;
    next.sequence = frame.data[15];
    next.iwls_raw = words[6];
    for (unsigned i = 0; i < 6; ++i) {
        if (words[i] == (i < 4 ? 0x8000u : 0xffffu)) next.invalid_mask |= 1u << i;
        if (next.invalid_mask & (1u << i)) words[i] = 0;
    }
    const auto milliamps = [](int32_t code) {
        return (code >= 0x8000 ? code - 0x10000 : code) * 10;
    };
    next.iref_ma = milliamps(words[0]);
    next.ir_ma = milliamps(words[1]);
    next.ic_ma = milliamps(words[2]);
    next.iwls_ma = milliamps(words[3]);
    next.vr_mv = words[4];
    next.vc_mv = words[5];
    next.last_rx_ms = now_ms;
    next.last_rx_us = received_us;
    next.online = true;

    const Detail::StateGuard guard;
    next.rx_count = state_.rx_count + 1u;
    state_ = next;
    return true;
}

bool SupCapV3Meter::snapshot(SupCapV3MeterState& out) const {
    const Detail::StateGuard guard;
    if (state_.online && SRNOS_TimeMs() - state_.last_rx_ms > offline_ms_) state_.online = false;
    out = state_;
    return out.online;
}

SRNOS_CANFDResult SupCapV3Meter_AttachCan(SRNOS_CANChannel channel, SupCapV3Meter* meter) {
    if (!meter || meter->status_id > 0x7ffu) return SRNOS_CANFD_INVALID;
#if SRNOS_CAN_ROUTER_LINK_ROLE != SRNOS_CAN_ROUTER_LINK_ROLE_OFF
    if (SRNOS_CANChannelIsRouterLink(channel)) {
        return SRNOS_CANRouterLinkBindMeter(meter->status_id, [](const SRNOS_CANFDFrame* frame, uint32_t now, void* user) {
            return static_cast<SupCapV3Meter*>(user)->onRxFeedback(*frame, now);
        }, meter);
    }
#endif
    return SRNOS_CANFDSubscribeRaw(channel, {meter->status_id, 0u},
        [](SRNOS_CANChannel, const SRNOS_CANFDFrame* frame, void* user) {
            static_cast<SupCapV3Meter*>(user)->onRxFeedback(*frame, SRNOS_TimeMs());
        }, meter);
}

} // namespace SRNOS::Devices
