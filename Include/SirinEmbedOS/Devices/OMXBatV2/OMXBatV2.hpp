#ifndef SRNOS_OMX_BAT_V2_HPP
#define SRNOS_OMX_BAT_V2_HPP

#include "SirinEmbedOS/IO/CAN/Router/CAN.h"
#include <cstdint>

namespace SRNOS::Devices {

enum class OMXBatV2PowerStatus : uint8_t {
    Fail = 0, Ok = 1, Off = 2, ShutdownPending = 3
};

// Values and validity describe the last accepted frame. Check online before
// using them as current measurements. A missing value is stored as zero.
struct OMXBatV2State {
    uint32_t last_rx_ms = 0;
    uint32_t rx_count = 0;
    int32_t current_ma = 0;
    uint16_t battery_mv = 0;
    uint16_t output_mv = 0;
    int16_t battery_temp_c = 0;
    int16_t mos_temp_c = 0;
    uint8_t soc_percent = 0;
    OMXBatV2PowerStatus power_status = OMXBatV2PowerStatus::Fail;
    bool pgd = false;
    bool switch_on = false;
    bool uart_online = false; // Battery UART as reported by the board.
    bool online = false;      // CAN feedback freshness at snapshot time.
    bool battery_voltage_valid = false;
    bool output_voltage_valid = false;
    bool current_valid = false;
    bool battery_temp_valid = false;
    bool mos_temp_valid = false;
    bool soc_valid = false;
};

// One object per CAN endpoint. Task context only. No TX or periodic tick.
class OMXBatV2 {
public:
    static constexpr uint16_t status_id = 0x620u;
    static constexpr uint16_t period_ms = 250u;
    explicit constexpr OMXBatV2(uint16_t rx_id = status_id) : rx_id_(rx_id) {}
    OMXBatV2(const OMXBatV2&) = delete;
    OMXBatV2& operator=(const OMXBatV2&) = delete;

    uint16_t rxId() const { return rx_id_; }
    void set_offline_timeout(uint32_t ms);
    // Called by the router with its SRNOS_TimeMs() dispatch time.
    void onRxFeedback(const SRNOS_CANFrame& frame, uint32_t now_ms);
    // A successful copy may be offline, including before the first frame.
    bool snapshot(OMXBatV2State& out) const;
    OMXBatV2State state() const {
        OMXBatV2State out{};
        snapshot(out);
        return out;
    }

private:
    friend const SRNOS_CANAdapterOps* OMXBatV2_CanOps();
    const uint16_t rx_id_;
    uint32_t offline_ms_ = 4u * period_ms;
    mutable OMXBatV2State state_{};
};

// Startup only. The caller owns the object for the entire registration.
// Attach/detach return the Classic CAN router result (0 on success).
const SRNOS_CANAdapterOps* OMXBatV2_CanOps();
int OMXBatV2_AttachCan(SRNOS_CANChannel ch, OMXBatV2* obj);
int OMXBatV2_DetachCan(SRNOS_CANChannel ch, OMXBatV2* obj);

} // namespace SRNOS::Devices

#endif
