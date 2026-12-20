#include "SirinEmbedOS/Devices/OMXBatV2/OMXBatV2.hpp"
#include "SirinEmbedOS/Core/Endian.hpp"
#include "SirinEmbedOS/Kernel/Thread.h"
#include "../state_guard.hpp"

namespace SRNOS::Devices {

void OMXBatV2::onRxFeedback(const SRNOS_CANFrame& frame, uint32_t now_ms) {
    if (frame.flags != 0u || frame.dlc != 8u || frame.id != rx_id_ || rx_id_ > 0x7ffu) return;

    // OMX-BATV2 can_status_encode packs three 12-bit fields starting at bit 0.
    const Memory::ByteSpan data(frame.data);
    uint64_t bits = 0;
    if (!Endian::loadLE64(data, 0u, bits)) return;
    const unsigned battery = bits & 0xfffu;
    const unsigned output = (bits >> 12) & 0xfffu;
    const int current = (bits >> 24) & 0xfffu;
    const uint8_t soc = frame.data[7] & 0x7fu;

    OMXBatV2State next{};
    next.power_status = static_cast<OMXBatV2PowerStatus>((bits >> 36) & 3u);
    next.pgd = (frame.data[4] & 0x40u) != 0;
    next.switch_on = (frame.data[4] & 0x80u) != 0;
    next.uart_online = (frame.data[7] & 0x80u) != 0;

    // The board's own ADC readings remain available without battery UART.
    next.output_voltage_valid = output != 0xfffu;
    next.mos_temp_valid = frame.data[6] != 0xffu;
    if (next.output_voltage_valid) next.output_mv = output * 10u;
    if (next.mos_temp_valid) next.mos_temp_c = int(frame.data[6]) - 40;

    next.battery_voltage_valid = next.uart_online && battery != 0xfffu;
    next.current_valid = next.uart_online && current != 0x800;
    next.battery_temp_valid = next.uart_online && frame.data[5] != 0xffu;
    next.soc_valid = next.uart_online && soc <= 100u;
    if (next.battery_voltage_valid) next.battery_mv = battery * 10u;
    if (next.current_valid) {
        const int deciamps = current >= 0x800 ? current - 0x1000 : current;
        next.current_ma = deciamps * 100;
    }
    if (next.battery_temp_valid) next.battery_temp_c = int(frame.data[5]) - 40;
    if (next.soc_valid) next.soc_percent = soc;
    next.last_rx_ms = now_ms;
    next.online = true;

    const Detail::StateGuard guard;
    next.rx_count = state_.rx_count + 1u;
    state_ = next;
}

void OMXBatV2::set_offline_timeout(uint32_t ms) {
    const Detail::StateGuard guard;
    offline_ms_ = ms;
}

bool OMXBatV2::snapshot(OMXBatV2State& out) const {
    // Read time and sample under the same guard. Expire on read so an RX-only
    // bus does not wake its TX worker every millisecond for a 4 Hz device.
    const Detail::StateGuard guard;
    if (state_.online && SRNOS_TimeMs() - state_.last_rx_ms > offline_ms_)
        state_.online = false;
    out = state_;
    return true;
}

const SRNOS_CANAdapterOps* OMXBatV2_CanOps() {
    static constexpr SRNOS_CANAdapterOps ops = {
        [](void* obj) -> size_t { return obj ? 1u : 0u; },
        [](void* obj, size_t index, SRNOS_CANRxFilter* out) {
            if (!obj || index != 0u || !out) return false;
            *out = {static_cast<OMXBatV2*>(obj)->rxId(), 0u};
            return true;
        },
        [](void* obj, const SRNOS_CANFrame* frame, uint32_t now_ms) {
            if (obj && frame) static_cast<OMXBatV2*>(obj)->onRxFeedback(*frame, now_ms);
        },
        nullptr, nullptr, nullptr, // No poll_tx, commit_tx or tick.
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
        [](void* obj, size_t index, SRNOS_CANRouteDescriptor* out) {
            if (!obj || index != 0u || !out) return false;
            *out = {};
            out->id = static_cast<OMXBatV2*>(obj)->rxId();
            out->period_ms = OMXBatV2::period_ms;
            out->direction = SRNOS_CAN_ROUTE_RX;
            out->length = 8u;
            out->group_slot = SRNOS_CAN_ROUTE_RAW_SLOT;
            out->delivery = SRNOS_CAN_ROUTE_PERIODIC;
            return true;
        },
        [](void* obj) {
            const Detail::StateGuard guard;
            if (obj) static_cast<OMXBatV2*>(obj)->state_ = {};
        },
        [](void* obj) {
            const Detail::StateGuard guard;
            if (obj) static_cast<OMXBatV2*>(obj)->state_.online = false;
        },
        nullptr,
#endif
    };
    return &ops;
}

int OMXBatV2_AttachCan(SRNOS_CANChannel ch, OMXBatV2* obj) {
    return SRNOS_CANRouterAttachAdapter(ch, obj, OMXBatV2_CanOps(), 0u);
}

int OMXBatV2_DetachCan(SRNOS_CANChannel ch, OMXBatV2* obj) {
    return SRNOS_CANRouterDetachAdapter(ch, obj);
}

} // namespace SRNOS::Devices
