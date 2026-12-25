#ifndef SRNOS_SUPCAP_V3_METER_HPP
#define SRNOS_SUPCAP_V3_METER_HPP

#include "SirinEmbedOS/IO/CAN/FD/CANFD.h"
#include <cstdint>

namespace SRNOS::Devices {

struct SupCapV3MeterState {
    uint32_t last_rx_ms = 0;
    uint32_t last_rx_us = 0; // Low 32 bits of the local RX worker clock.
    uint32_t rx_count = 0;
    int32_t iref_ma = 0, ir_ma = 0, ic_ma = 0, iwls_ma = 0;
    uint16_t vr_mv = 0, vc_mv = 0, iwls_raw = 0;
    // Bits 0..5 invalidate IREF, IR, IC, IWLS, VR, VC respectively. Invalid fields are zero.
    uint8_t invalid_mask = 0x3f;
    uint8_t sequence = 0;
    bool iwls_estimate = false;
    bool default_calibration = false;
    bool online = false;
};

class SupCapV3Meter {
public:
    const uint16_t status_id;
    explicit constexpr SupCapV3Meter(uint32_t offline_ms = 4u) : SupCapV3Meter(0x6a0u, offline_ms) {}
    constexpr SupCapV3Meter(uint16_t id, uint32_t offline_ms) : status_id(id), offline_ms_(offline_ms) {}
    SupCapV3Meter(const SupCapV3Meter&) = delete;
    SupCapV3Meter& operator=(const SupCapV3Meter&) = delete;

    // Task context. A rejected frame leaves the previous sample and timestamp intact.
    bool onRxFeedback(const SRNOS_CANFDFrame& frame, uint32_t now_ms);
    // Copies the last sample, returning its freshness independently of channel validity.
    bool snapshot(SupCapV3MeterState& out) const;

private:
    const uint32_t offline_ms_;
    mutable SupCapV3MeterState state_{};
};

// Startup only. Declare RouterLink first if sharing its controller. Object must outlive RX.
SRNOS_CANFDResult SupCapV3Meter_AttachCan(SRNOS_CANChannel channel, SupCapV3Meter* meter);

} // namespace SRNOS::Devices

#endif
