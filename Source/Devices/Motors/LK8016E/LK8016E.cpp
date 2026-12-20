// LK8016E.cpp
// MG-supported commands: 0x80/0x88/0x81/0xA1/0xA2/0xA3..0xA8/0x280
// Note: 0xA0 open-loop power/voltage is MS-only and not supported by MG.
#include "../../state_guard.hpp"
#include "SirinEmbedOS/Devices/Motors/LK8016E/LK8016E.hpp"
#include <cstring>
#include <cmath>

namespace SRNOS::Devices {

#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
struct Detail::LK8016ECanAdapter {
  static void reset(void* obj) {
    if (!obj) return;
    auto& motor = *static_cast<LK8016E*>(obj);
    const StateGuard guard;
    motor.ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::Torque), std::memory_order_relaxed);
    motor.cmd_iq_raw_.store(0, std::memory_order_relaxed);
    motor.cmd_speed_raw_.store(0, std::memory_order_relaxed);
    motor.pos_multi_raw_.store(0, std::memory_order_relaxed);
    motor.pos_multi_maxspd_.store(0, std::memory_order_relaxed);
    motor.pos_single_dir_.store(0, std::memory_order_relaxed);
    motor.pos_single_raw_.store(0, std::memory_order_relaxed);
    motor.pos_single_maxspd_.store(0, std::memory_order_relaxed);
    motor.pos_inc_raw_.store(0, std::memory_order_relaxed);
    motor.pos_inc_maxspd_.store(0, std::memory_order_relaxed);
    motor.pending_cmd_.store(0, std::memory_order_relaxed);
    motor.state_ = {};
    motor.state_.motor_id = motor.motor_id_;
  }
  static void gap(void* obj) {
    if (!obj) return;
    auto& motor = *static_cast<LK8016E*>(obj);
    const StateGuard guard;
    motor.state_.online = false;
    /* This driver receives absolute multi-turn position in 0x92 replies;
     * it does not synthesize a software unwrap from single-turn encoders. */
    motor.state_.multi_turn_valid = false;
    motor.state_.last_encoder_rx_ms = 0u;
    motor.state_.last_multi_turn_rx_ms = 0u;
  }
  static bool stop(void* obj, SRNOS_CANFrame* out) {
    if (!obj || !out) return false;
    const auto& motor = *static_cast<const LK8016E*>(obj);
    SRNOS_CANFrame frame{};
    frame.id = motor.rxId();
    frame.dlc = 8u;
    frame.data[0] = 0x80u; // Same drive-disable action as request_disable().
    *out = frame;
    return true;
  }
};
#endif

namespace {
  static inline int16_t rd_le_i16(const uint8_t* p) {
    return static_cast<int16_t>(static_cast<uint16_t>(p[0]) |
                                (static_cast<uint16_t>(p[1]) << 8));
  }
  static inline uint16_t rd_le_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
  }
  static inline int64_t rd_le_i56_sext(const uint8_t* p) {
    uint64_t v = 0u;
    for (int i = 0; i < 7; ++i) {
      v |= (static_cast<uint64_t>(p[i]) << (8 * i));
    }
    if ((p[6] & 0x80u) != 0u) {
      v |= 0xFF00000000000000ull;
    }
    return static_cast<int64_t>(v);
  }
  static inline void wr_le_i16(uint8_t* p, int16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  }
  static inline void wr_le_u16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  }
  static inline void wr_le_i32(uint8_t* p, int32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
  }
  static inline void wr_le_u32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
  }
  static inline int16_t clamp_iq_broadcast(int32_t v) {
    if (v > 2000) v = 2000;
    if (v < -2000) v = -2000;
    return static_cast<int16_t>(v);
  }
  static inline uint16_t clamp_u16_from_f(float v) {
    if (v < 0.0f) v = 0.0f;
    if (v > 65535.0f) v = 65535.0f;
    return static_cast<uint16_t>(v + 0.5f);
  }
  static inline float wrap_0_360_deg(float deg) {
    float d = std::fmod(deg, 360.0f);
    if (d < 0.0f) d += 360.0f;
    return d;
  }
  static inline bool is_pending_cmd(uint8_t cmd) {
    return cmd == 0x80 || cmd == 0x88 || cmd == 0x81 || cmd == 0x90 || cmd == 0x92;
  }
} // namespace

LK8016E::LK8016E(uint8_t id)
: motor_id_(id) {}

void LK8016E::set_iq_raw(int16_t iq_raw)
{
  const Detail::StateGuard guard;
  cmd_iq_raw_.store(clamp_iq_raw(iq_raw), std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::Torque), std::memory_order_relaxed);
}

void LK8016E::set_iq_A(float iq_A)
{
  float max_A = torque_current_max_A_.load(std::memory_order_relaxed);
  if (max_A <= 0.0f) {
    max_A = 33.0f;
  }
  const float raw = (iq_A / max_A) * 2048.0f;
  set_iq_raw(clamp_iq_raw(static_cast<int32_t>(raw)));
}

void LK8016E::set_speed_control_raw(int32_t sc)
{
  const Detail::StateGuard guard;
  cmd_speed_raw_.store(sc, std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::Speed), std::memory_order_relaxed);
}

void LK8016E::set_speed_dps(float dps)
{
  const float raw = dps * 100.0f;
  set_speed_control_raw(static_cast<int32_t>(raw));
}

void LK8016E::set_angle_control_raw(int32_t angle_raw)
{
  const Detail::StateGuard guard;
  pos_multi_raw_.store(angle_raw, std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::PosMulti), std::memory_order_relaxed);
}

void LK8016E::set_angle_deg(float deg)
{
  const int32_t raw = static_cast<int32_t>(deg * 100.0f);
  set_angle_control_raw(raw);
}

void LK8016E::set_angle_with_max_speed_raw(int32_t angle_raw, uint16_t max_dps)
{
  const Detail::StateGuard guard;
  pos_multi_raw_.store(angle_raw, std::memory_order_relaxed);
  pos_multi_maxspd_.store(max_dps, std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::PosMultiMaxSpeed), std::memory_order_relaxed);
}

void LK8016E::set_angle_deg_max_speed(float deg, float max_dps)
{
  const int32_t raw = static_cast<int32_t>(deg * 100.0f);
  set_angle_with_max_speed_raw(raw, clamp_u16_from_f(max_dps));
}

void LK8016E::set_circle_angle_raw(uint32_t angle_raw, uint8_t dir)
{
  const Detail::StateGuard guard;
  pos_single_raw_.store(angle_raw, std::memory_order_relaxed);
  pos_single_dir_.store(static_cast<uint8_t>(dir ? 1u : 0u), std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::PosSingle), std::memory_order_relaxed);
}

void LK8016E::set_circle_angle_deg(float deg, bool ccw)
{
  const float d = wrap_0_360_deg(deg);
  const uint32_t raw = static_cast<uint32_t>(d * 100.0f);
  set_circle_angle_raw(raw, ccw ? 1u : 0u);
}

void LK8016E::set_circle_angle_raw_max_speed(uint32_t angle_raw, uint8_t dir, uint16_t max_dps)
{
  const Detail::StateGuard guard;
  pos_single_raw_.store(angle_raw, std::memory_order_relaxed);
  pos_single_dir_.store(static_cast<uint8_t>(dir ? 1u : 0u), std::memory_order_relaxed);
  pos_single_maxspd_.store(max_dps, std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::PosSingleMaxSpeed), std::memory_order_relaxed);
}

void LK8016E::set_circle_angle_deg_max_speed(float deg, bool ccw, float max_dps)
{
  const float d = wrap_0_360_deg(deg);
  const uint32_t raw = static_cast<uint32_t>(d * 100.0f);
  set_circle_angle_raw_max_speed(raw, ccw ? 1u : 0u, clamp_u16_from_f(max_dps));
}

void LK8016E::set_inc_angle_raw(int32_t inc_raw)
{
  const Detail::StateGuard guard;
  pos_inc_raw_.store(inc_raw, std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::PosInc), std::memory_order_relaxed);
}

void LK8016E::set_inc_angle_deg(float deg)
{
  const int32_t raw = static_cast<int32_t>(deg * 100.0f);
  set_inc_angle_raw(raw);
}

void LK8016E::set_inc_angle_raw_max_speed(int32_t inc_raw, uint16_t max_dps)
{
  const Detail::StateGuard guard;
  pos_inc_raw_.store(inc_raw, std::memory_order_relaxed);
  pos_inc_maxspd_.store(max_dps, std::memory_order_relaxed);
  ctrl_mode_.store(static_cast<uint8_t>(LK8016EMode::PosIncMaxSpeed), std::memory_order_relaxed);
}

void LK8016E::set_inc_angle_deg_max_speed(float deg, float max_dps)
{
  const int32_t raw = static_cast<int32_t>(deg * 100.0f);
  set_inc_angle_raw_max_speed(raw, clamp_u16_from_f(max_dps));
}

void LK8016E::request_enable()
{
  pending_cmd_.store(0x88, std::memory_order_relaxed);
}

void LK8016E::request_disable()
{
  pending_cmd_.store(0x80, std::memory_order_relaxed);
}

void LK8016E::request_stop()
{
  pending_cmd_.store(0x81, std::memory_order_relaxed);
}

void LK8016E::request_read_single_turn_encoder()
{
  pending_cmd_.store(0x90, std::memory_order_relaxed);
}

void LK8016E::request_read_multi_turn_angle()
{
  pending_cmd_.store(0x92, std::memory_order_relaxed);
}

void LK8016E::onRxFeedback(const CANFrame& f, uint32_t now_ms)
{
  if (f.is_ext || f.dlc < 8 || f.id != rxId()) {
    return;
  }

  const uint8_t cmd = f.data[0];
  const bool is_mg_status = (cmd >= 0xA1u && cmd <= 0xA8u);
  const bool is_basic_ack = (cmd == 0x80u || cmd == 0x81u || cmd == 0x88u);
  const bool is_encoder_read = (cmd == 0x90u);
  const bool is_multi_turn_read = (cmd == 0x92u);
  if (!is_mg_status && !is_basic_ack && !is_encoder_read && !is_multi_turn_read) {
    return;
  }

  const int16_t iq_raw = is_mg_status ? rd_le_i16(&f.data[2]) : 0;
  float max_A = torque_current_max_A_.load(std::memory_order_relaxed);
  if (max_A <= 0.0f) max_A = 33.0f;
  const float iq_A = static_cast<float>(iq_raw) / 2048.0f * max_A;
  const int64_t multi_turn_cdeg = is_multi_turn_read ? rd_le_i56_sext(&f.data[1]) : 0;
  const float multi_turn_deg = static_cast<float>(multi_turn_cdeg) * 0.01f;

  const Detail::StateGuard guard;
  LK8016EState s = state_;

  s.motor_id = motor_id_;
  s.last_rx_ms = now_ms;
  s.online = true;
  s.rx_count++;

  if (is_mg_status) {
    s.temperature_C = static_cast<int8_t>(f.data[1]);
    s.iq_raw = iq_raw;
    s.iq_A = iq_A;
    s.speed_dps = rd_le_i16(&f.data[4]);
    s.encoder_raw = rd_le_u16(&f.data[6]);
    s.last_encoder_rx_ms = now_ms;
    s.encoder_rx_count++;
  } else if (is_encoder_read) {
    s.encoder_raw = rd_le_u16(&f.data[6]);
    s.last_encoder_rx_ms = now_ms;
    s.encoder_rx_count++;
  } else if (is_multi_turn_read) {
    s.multi_turn_angle_cdeg = multi_turn_cdeg;
    s.multi_turn_angle_deg = multi_turn_deg;
    s.multi_turn_valid = true;
    s.last_multi_turn_rx_ms = now_ms;
    s.multi_turn_rx_count++;
  }
  s.last_cmd = cmd;

  state_ = s;
}

void LK8016E::tick(uint32_t now_ms) {
    const Detail::StateGuard guard;
    if (state_.online && Detail::feedbackExpired(now_ms, state_.last_rx_ms,
                                                offline_ms_.load(std::memory_order_relaxed))) {
        state_.online = false;
    }
}

bool LK8016E::snapshot(LK8016EState& out) const {
    const Detail::StateGuard guard;
    out = state_;
    return true;
}

bool LK8016E::exportTxRaw8(uint16_t* sid, uint8_t out[8]) const
{
  if (!sid || !out) {
    return false;
  }

  *sid = rxId();

  struct Command {
    LK8016EMode mode;
    int16_t iq;
    int32_t speed, multi;
    uint16_t multi_speed;
    uint32_t single;
    uint8_t direction;
    uint16_t single_speed;
    int32_t increment;
    uint16_t increment_speed;
  } command;
  {
    const Detail::StateGuard guard;
    command = {static_cast<LK8016EMode>(ctrl_mode_.load(std::memory_order_relaxed)),
      cmd_iq_raw_.load(std::memory_order_relaxed),
      cmd_speed_raw_.load(std::memory_order_relaxed),
      pos_multi_raw_.load(std::memory_order_relaxed),
      pos_multi_maxspd_.load(std::memory_order_relaxed),
      pos_single_raw_.load(std::memory_order_relaxed),
      pos_single_dir_.load(std::memory_order_relaxed),
      pos_single_maxspd_.load(std::memory_order_relaxed),
      pos_inc_raw_.load(std::memory_order_relaxed),
      pos_inc_maxspd_.load(std::memory_order_relaxed)};
  }
  const auto mode = command.mode;
  switch (mode) {
    case LK8016EMode::Speed: {
      const int32_t sc = command.speed;
      out[0] = 0xA2;
      out[1] = 0;
      out[2] = 0;
      out[3] = 0;
      wr_le_i32(&out[4], sc);
      return true;
    }
    case LK8016EMode::PosMulti: {
      const int32_t ang = command.multi;
      out[0] = 0xA3;
      out[1] = 0;
      out[2] = 0;
      out[3] = 0;
      wr_le_i32(&out[4], ang);
      return true;
    }
    case LK8016EMode::PosMultiMaxSpeed: {
      const int32_t ang = command.multi;
      const uint16_t ms = command.multi_speed;
      out[0] = 0xA4;
      out[1] = 0;
      wr_le_u16(&out[2], ms);
      wr_le_i32(&out[4], ang);
      return true;
    }
    case LK8016EMode::PosSingle: {
      const uint32_t ang = command.single;
      const uint8_t dir = command.direction;
      out[0] = 0xA5;
      out[1] = dir;
      out[2] = 0;
      out[3] = 0;
      wr_le_u32(&out[4], ang);
      return true;
    }
    case LK8016EMode::PosSingleMaxSpeed: {
      const uint32_t ang = command.single;
      const uint8_t dir = command.direction;
      const uint16_t ms = command.single_speed;
      out[0] = 0xA6;
      out[1] = dir;
      wr_le_u16(&out[2], ms);
      wr_le_u32(&out[4], ang);
      return true;
    }
    case LK8016EMode::PosInc: {
      const int32_t ang = command.increment;
      out[0] = 0xA7;
      out[1] = 0;
      out[2] = 0;
      out[3] = 0;
      wr_le_i32(&out[4], ang);
      return true;
    }
    case LK8016EMode::PosIncMaxSpeed: {
      const int32_t ang = command.increment;
      const uint16_t ms = command.increment_speed;
      out[0] = 0xA8;
      out[1] = 0;
      // Protocol text may mention uint32, but the frame only carries 2 bytes at data[2..3].
      wr_le_u16(&out[2], ms);
      wr_le_i32(&out[4], ang);
      return true;
    }
    case LK8016EMode::Torque:
    default:
      break;
  }

  const int16_t iq = clamp_iq_raw(command.iq);
  out[0] = 0xA1;
  out[1] = 0;
  out[2] = 0;
  out[3] = 0;
  wr_le_i16(&out[4], iq);
  out[6] = 0;
  out[7] = 0;
  return true;
}

bool LK8016E::exportPendingTxRaw8(uint16_t* sid, uint8_t out[8], uint8_t* cmd_token) const
{
  if (!sid || !out || !cmd_token) {
    return false;
  }

  const uint8_t cmd = pending_cmd_.load(std::memory_order_acquire);
  if (!is_pending_cmd(cmd)) {
    return false;
  }

  *sid = rxId();
  *cmd_token = cmd;
  out[0] = cmd;
  for (int i = 1; i < 8; ++i) out[i] = 0;
  return true;
}

void LK8016E::commitPendingTx(uint8_t cmd_token) const
{
  if (!is_pending_cmd(cmd_token)) {
    return;
  }
  uint8_t expected = cmd_token;
  (void)pending_cmd_.compare_exchange_strong(expected,
                                             0u,
                                             std::memory_order_acq_rel,
                                             std::memory_order_acquire);
}

void LK8016E_CollectTxFrames(LK8016E* const motors[],
                             std::size_t n,
                             CANFrame out[],
                             std::size_t& out_count)
{
  std::size_t idx = 0;
  for (std::size_t i = 0; i < n; ++i) {
    LK8016E* m = motors[i];
    if (!m) {
      continue;
    }

    uint16_t sid;
    uint8_t payload[8];
    if (!m->exportTxRaw8(&sid, payload)) {
      continue;
    }

    CANFrame f{};
    f.id     = sid;
    f.is_ext = false;
    f.dlc    = 8;
    std::memcpy(f.data, payload, 8);

    out[idx++] = f;
  }
  out_count = idx;
}

bool LK8016E_ExportBroadcast280(int16_t iq1, int16_t iq2, int16_t iq3, int16_t iq4, CANFrame* out)
{
  if (!out) return false;

  out->id = 0x280;
  out->is_ext = false;
  out->dlc = 8;

  // Broadcast uses [-2000,2000] raw (~[-32A,32A]); single motor uses [-2048,2048] (~[-33A,33A]).
  // Note: broadcast requires host config and should not be mixed with single-motor commands.
  const int16_t c1 = clamp_iq_broadcast(iq1);
  const int16_t c2 = clamp_iq_broadcast(iq2);
  const int16_t c3 = clamp_iq_broadcast(iq3);
  const int16_t c4 = clamp_iq_broadcast(iq4);

  wr_le_i16(&out->data[0], c1);
  wr_le_i16(&out->data[2], c2);
  wr_le_i16(&out->data[4], c3);
  wr_le_i16(&out->data[6], c4);
  return true;
}

namespace {
CANFrame to_adp_frame(const SRNOS_CANFrame* frame) {
  CANFrame out{};
  if (!frame) return out;
  out.id = frame->id;
  out.dlc = frame->dlc;
  out.is_ext = (frame->flags & SRNOS_CAN_FRAME_FLAG_EXT) != 0u;
  std::memcpy(out.data, frame->data, sizeof(out.data));
  return out;
}

void fill_raw_item(SRNOS_CANTxItem* item, uint16_t sid, const uint8_t payload[8], uintptr_t token) {
  std::memset(item, 0, sizeof(*item));
  item->format = SRNOS_CAN_TX_FORMAT_RAW_FRAME;
  item->token = token;
  item->frame.id = sid;
  item->frame.dlc = 8u;
  item->frame.flags = 0u;
  for (size_t i = 0u; i < sizeof(item->frame.data); ++i) {
    item->frame.data[i] = payload[i];
  }
}

size_t lk8016e_rx_filter_count(void* obj) {
  return obj ? 1u : 0u;
}

bool lk8016e_rx_filter_at(void* obj, size_t index, SRNOS_CANRxFilter* out) {
  if (!obj || !out || index != 0u) return false;
  auto* motor = static_cast<LK8016E*>(obj);
  out->id = motor->rxId();
  out->flags = 0u;
  return true;
}

void lk8016e_on_rx(void* obj, const SRNOS_CANFrame* frame, uint32_t now_ms) {
  if (!obj || !frame) return;
  static_cast<LK8016E*>(obj)->onRxFeedback(to_adp_frame(frame), now_ms);
}

size_t lk8016e_poll_tx(void* obj,
                       SRNOS_CANTxKind kind,
                       SRNOS_CANTxItem* out,
                       size_t max,
                       uint32_t now_ms) {
  (void)now_ms;
  if (!obj || !out || max == 0u) return 0u;

  auto* motor = static_cast<LK8016E*>(obj);
  uint16_t sid = 0u;
  uint8_t payload[8] = {0};

  if (kind == SRNOS_CAN_TX_KIND_URGENT) {
    uint8_t token = 0u;
    if (!motor->exportPendingTxRaw8(&sid, payload, &token)) return 0u;
    fill_raw_item(&out[0], sid, payload, static_cast<uintptr_t>(token));
    return 1u;
  }

  if (kind == SRNOS_CAN_TX_KIND_PERIODIC) {
    if (!motor->exportTxRaw8(&sid, payload)) return 0u;
    fill_raw_item(&out[0], sid, payload, 0u);
    return 1u;
  }

  return 0u;
}

void lk8016e_commit_tx(void* obj,
                       SRNOS_CANTxKind kind,
                       const SRNOS_CANTxItem* item,
                       SRNOS_CANTxResult result) {
  if (!obj || !item) return;
  if (kind == SRNOS_CAN_TX_KIND_URGENT && result == SRNOS_CAN_TX_RESULT_ACCEPTED) {
    static_cast<LK8016E*>(obj)->commitPendingTx(static_cast<uint8_t>(item->token));
  }
}

void lk8016e_tick(void* obj, uint32_t now_ms) {
  if (!obj) return;
  static_cast<LK8016E*>(obj)->tick(now_ms);
}

#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
bool lk8016e_describe(void* obj, size_t index, SRNOS_CANRouteDescriptor* out) {
  if (!obj || !out || index > 2u) return false;
  const auto* motor = static_cast<const LK8016E*>(obj);
  SRNOS_CANRouteDescriptor route{};
  route.id = motor->rxId();
  route.length = 8u;
  route.group_slot = SRNOS_CAN_ROUTE_RAW_SLOT;
  route.direction = index == 0u ? SRNOS_CAN_ROUTE_RX : SRNOS_CAN_ROUTE_TX;
  route.period_ms = index == 0u ? 1u : 0u;
  route.delivery = index == 2u ? SRNOS_CAN_ROUTE_EVENT : SRNOS_CAN_ROUTE_PERIODIC;
  *out = route;
  return true;
}

#endif
const SRNOS_CANAdapterOps s_lk8016e_can_ops = {
    lk8016e_rx_filter_count,
    lk8016e_rx_filter_at,
    lk8016e_on_rx,
    lk8016e_poll_tx,
    lk8016e_commit_tx,
    lk8016e_tick,
#if SRNOS_CAN_ROUTER_LINK_ROLE == SRNOS_CAN_ROUTER_LINK_ROLE_MASTER
    lk8016e_describe,
    Detail::LK8016ECanAdapter::reset,
    Detail::LK8016ECanAdapter::gap,
    Detail::LK8016ECanAdapter::stop,
#endif
};
} // namespace

const SRNOS_CANAdapterOps* LK8016E_CanOps() {
  return &s_lk8016e_can_ops;
}

int LK8016E_AttachCan(SRNOS_CANChannel ch, LK8016E* obj, uint32_t period_ms) {
  return SRNOS_CANRouterAttachAdapter(ch, obj, LK8016E_CanOps(), period_ms);
}

int LK8016E_DetachCan(SRNOS_CANChannel ch, LK8016E* obj) {
  return SRNOS_CANRouterDetachAdapter(ch, obj);
}

} // namespace SRNOS::Devices
