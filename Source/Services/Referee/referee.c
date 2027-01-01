#include "SirinEmbedOS/Services/Referee/referee.h"
#include "referee_internal.h"
#include "SirinEmbedOS/Core/C/Array.h"

#include <string.h>
#include "cmsis_os2.h"
#include "FreeRTOS.h"
#include "task.h"
#include "SirinEmbedOS/Services/Referee/Transmitter/RefereeTransmitter.h"
static uint32_t SRNOS_RefereeNowMs(void) {return (uint32_t)((uint64_t)osKernelGetTickCount()*1000u/osKernelGetTickFreq());}

#include "SirinEmbedOS/Core/Memory/MemorySections.h"

#ifndef SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#define SRNOS_REFEREE_TIMEOUT_DEFAULT_MS 1000u
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_GAME_STATUS_MS
#define SRNOS_REFEREE_TIMEOUT_GAME_STATUS_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_GAME_RESULT_MS
#define SRNOS_REFEREE_TIMEOUT_GAME_RESULT_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_GAME_ROBOT_HP_MS
#define SRNOS_REFEREE_TIMEOUT_GAME_ROBOT_HP_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_EVENT_DATA_MS
#define SRNOS_REFEREE_TIMEOUT_EVENT_DATA_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_REFEREE_WARNING_MS
#define SRNOS_REFEREE_TIMEOUT_REFEREE_WARNING_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_DART_INFO_MS
#define SRNOS_REFEREE_TIMEOUT_DART_INFO_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_ROBOT_STATE_MS
#define SRNOS_REFEREE_TIMEOUT_ROBOT_STATE_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_POWER_HEAT_MS
#define SRNOS_REFEREE_TIMEOUT_POWER_HEAT_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_ROBOT_POS_MS
#define SRNOS_REFEREE_TIMEOUT_ROBOT_POS_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_BUFF_MS
#define SRNOS_REFEREE_TIMEOUT_BUFF_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_ROBOT_HURT_MS
#define SRNOS_REFEREE_TIMEOUT_ROBOT_HURT_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_SHOOT_DATA_MS
#define SRNOS_REFEREE_TIMEOUT_SHOOT_DATA_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_BULLET_REMAINING_MS
#define SRNOS_REFEREE_TIMEOUT_BULLET_REMAINING_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_RFID_STATUS_MS
#define SRNOS_REFEREE_TIMEOUT_RFID_STATUS_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_DART_CLIENT_CMD_MS
#define SRNOS_REFEREE_TIMEOUT_DART_CLIENT_CMD_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_GROUND_ROBOT_POS_MS
#define SRNOS_REFEREE_TIMEOUT_GROUND_ROBOT_POS_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_RADAR_MARK_DATA_MS
#define SRNOS_REFEREE_TIMEOUT_RADAR_MARK_DATA_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_SENTRY_INFO_MS
#define SRNOS_REFEREE_TIMEOUT_SENTRY_INFO_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_RADAR_INFO_MS
#define SRNOS_REFEREE_TIMEOUT_RADAR_INFO_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_ROBOT_INTERACTIVE_MS
#define SRNOS_REFEREE_TIMEOUT_ROBOT_INTERACTIVE_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_MAP_COMMAND_MS
#define SRNOS_REFEREE_TIMEOUT_MAP_COMMAND_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_RADAR_MAP_DATA_MS
#define SRNOS_REFEREE_TIMEOUT_RADAR_MAP_DATA_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_PATH_DATA_MS
#define SRNOS_REFEREE_TIMEOUT_PATH_DATA_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif
#ifndef SRNOS_REFEREE_TIMEOUT_ROBOT_MAP_DATA_MS
#define SRNOS_REFEREE_TIMEOUT_ROBOT_MAP_DATA_MS SRNOS_REFEREE_TIMEOUT_DEFAULT_MS
#endif

// ================================ Section A: protocol constants & packed structs ================================
// Packed structs and cmd_id definitions are in referee.h for public access.

enum {
  SRNOS_REFEREE_HEADER_LEN = 5,
  SRNOS_REFEREE_CMDID_LEN = 2,
  SRNOS_REFEREE_CRC16_LEN = 2,
  SRNOS_REFEREE_FRAME_BUF_SIZE = 256,
  SRNOS_REFEREE_MAX_DATA_LEN = SRNOS_REFEREE_FRAME_BUF_SIZE - SRNOS_REFEREE_HEADER_LEN - SRNOS_REFEREE_CMDID_LEN - SRNOS_REFEREE_CRC16_LEN
};

#if (SRNOS_REFEREE_EVENT_RING_SIZE == 0u)
  #error "SRNOS_REFEREE_EVENT_RING_SIZE must be > 0"
#endif
#if ((SRNOS_REFEREE_EVENT_RING_SIZE & (SRNOS_REFEREE_EVENT_RING_SIZE - 1u)) != 0u)
  #error "SRNOS_REFEREE_EVENT_RING_SIZE must be power-of-two"
#endif

// ================================ Section B: CRC8 / CRC16 ================================
static uint8_t SRNOS_RefereeCrc8Calc(const uint8_t *data, uint16_t len)
{
  // CRC-8 (poly 0x31 reflected => 0x8C), init 0xFF, LSB-first
  uint8_t crc = 0xFFu;
  for (uint16_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x01u) ? (uint8_t)((crc >> 1) ^ 0x8Cu) : (uint8_t)(crc >> 1);
    }
  }
  return crc;
}
static uint16_t SRNOS_RefereeCrc16Calc(const uint8_t *data, uint16_t len)
{
  // CRC-16/CCITT reflected: poly 0x1021 reflected => 0x8408, init 0xFFFF, LSB-first
  uint16_t crc = 0xFFFFu;
  for (uint16_t i = 0; i < len; ++i) {
    crc ^= (uint16_t)data[i]; // XOR into low byte for reflected algorithm
    for (uint8_t bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x0001u) ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
    }
  }
  return crc;
}

static bool SRNOS_RefereeCrc8VerifyHeader(const uint8_t *hdr5)
{
  return SRNOS_RefereeCrc8Calc(hdr5, 4) == hdr5[4];
}

static bool SRNOS_RefereeCrc16VerifyFrame(const uint8_t *frame, uint16_t total_len)
{
  if (total_len < (SRNOS_REFEREE_HEADER_LEN + SRNOS_REFEREE_CMDID_LEN + SRNOS_REFEREE_CRC16_LEN)) {
    return false;
  }
  const uint16_t crc_calc = SRNOS_RefereeCrc16Calc(frame, (uint16_t)(total_len - SRNOS_REFEREE_CRC16_LEN));
  const uint16_t crc_rx = (uint16_t)(frame[total_len - 2] | (frame[total_len - 1] << 8));
  return crc_calc == crc_rx;
}

// One writer and task-only readers on this single-core target. A short
// critical section protects payloads (including packed fields) and their ages.
// The descriptor for each message drives dispatch, reads and bulk expiration.
// X(type suffix, snapshot field, command suffix, timeout suffix)
#define SRNOS_REFEREE_MESSAGES(X) \
  X(GameStatus, game_status, GAME_STATUS, GAME_STATUS) \
  X(GameResult, game_result, GAME_RESULT, GAME_RESULT) \
  X(GameRobotHp, game_robot_hp, GAME_ROBOT_HP, GAME_ROBOT_HP) \
  X(EventData, event_data, EVENT_DATA, EVENT_DATA) \
  X(RefereeWarning, SRNOS_RefereeWarning, REFEREE_WARNING, REFEREE_WARNING) \
  X(DartInfo, dart_info, DART_INFO, DART_INFO) \
  X(RobotState, robot_state, ROBOT_STATE, ROBOT_STATE) \
  X(PowerHeatData, power_heat_data, POWER_HEAT_DATA, POWER_HEAT) \
  X(RobotPos, robot_pos, ROBOT_POS, ROBOT_POS) \
  X(Buff, buff, BUFF, BUFF) \
  X(RobotHurt, robot_hurt, ROBOT_HURT, ROBOT_HURT) \
  X(ShootData, shoot_data, SHOOT_DATA, SHOOT_DATA) \
  X(BulletRemaining, bullet_remaining, BULLET_REMAINING, BULLET_REMAINING) \
  X(RfidStatus, rfid_status, RFID_STATUS, RFID_STATUS) \
  X(DartClientCmd, dart_client_cmd, DART_CLIENT_CMD, DART_CLIENT_CMD) \
  X(GroundRobotPosition, ground_robot_position, GROUND_ROBOT_POSITION, GROUND_ROBOT_POS) \
  X(RadarMarkData, radar_mark_data, RADAR_MARK_DATA, RADAR_MARK_DATA) \
  X(SentryInfo, sentry_info, SENTRY_INFO, SENTRY_INFO) \
  X(RadarInfo, radar_info, RADAR_INFO, RADAR_INFO) \
  X(InteractiveData, robot_interactive, ROBOT_INTERACTIVE_DATA, ROBOT_INTERACTIVE) \
  X(MapCommand, map_command, MAP_COMMAND, MAP_COMMAND) \
  X(RadarMapData, radar_map_data, RADAR_MAP_DATA, RADAR_MAP_DATA) \
  X(PathData, path_data, PATH_DATA, PATH_DATA) \
  X(RobotMapData, robot_map_data, ROBOT_MAP_DATA, ROBOT_MAP_DATA)

#define SRNOS_REFEREE_INDEX(name, field, cmd, timeout) SRNOS_REFEREE_INDEX_##cmd,
typedef enum {
  SRNOS_REFEREE_MESSAGES(SRNOS_REFEREE_INDEX)
  SRNOS_REFEREE_MESSAGE_COUNT
} SRNOS_RefereeIndex;
#undef SRNOS_REFEREE_INDEX

typedef struct {
  uint16_t cmd_id;
  uint16_t offset;
  uint16_t size;
  uint32_t timeout_ms;
} SRNOS_RefereeMessage;

#define SRNOS_REFEREE_CHECK(name, field, cmd, timeout)                          \
  _Static_assert(_Generic(&((SRNOS_RefereeSnapshot *)0)->field,                \
                         SRNOS_Referee##name *: 1, default: 0), #field " type mismatch");
SRNOS_REFEREE_MESSAGES(SRNOS_REFEREE_CHECK)
#undef SRNOS_REFEREE_CHECK

#define SRNOS_REFEREE_DESCRIPTOR(name, field, cmd, timeout)                     \
  {SRNOS_REFEREE_CMD_##cmd, offsetof(SRNOS_RefereeSnapshot, field),             \
   sizeof(SRNOS_Referee##name), SRNOS_REFEREE_TIMEOUT_##timeout##_MS},
static const SRNOS_RefereeMessage g_messages[] = {
  SRNOS_REFEREE_MESSAGES(SRNOS_REFEREE_DESCRIPTOR)
};
#undef SRNOS_REFEREE_DESCRIPTOR

/* Alternate wire sizes are allowlisted per command. Keep the old public
 * snapshot ABI and its atomic multi-field reads. Only the latest shape is valid. */
#define SRNOS_REFEREE_LAYOUTS(X) \
  X(GameRobotHp2026, GAME_ROBOT_HP) \
  X(GameRobotHp2027, GAME_ROBOT_HP) \
  X(EventData2027, EVENT_DATA) \
  X(RobotState2027, ROBOT_STATE) \
  X(Buff2027, BUFF) \
  X(RobotHurt2027, ROBOT_HURT) \
  X(RfidStatus2027, RFID_STATUS) \
  X(SentryInfo2027, SENTRY_INFO) \
  X(RadarInfo2027, RADAR_INFO) \
  X(RadarMapData2027, RADAR_MAP_DATA)
#define SRNOS_REFEREE_STORAGE(name, cmd) SRNOS_Referee##name name;
static struct {
  SRNOS_REFEREE_LAYOUTS(SRNOS_REFEREE_STORAGE)
} g_extended;
#undef SRNOS_REFEREE_STORAGE
static uint8_t g_wire_length[SRNOS_REFEREE_MESSAGE_COUNT];

static SRNOS_RefereeSnapshot g_snapshot;
static uint32_t g_updated_ms[SRNOS_REFEREE_MESSAGE_COUNT];
static SRNOS_RefereeEvent g_event_ring[SRNOS_REFEREE_EVENT_RING_SIZE];
static uint32_t g_event_write_seq;

// ================================ Section D: caller-bound UART DMA + IDLE receive ================================
static SRNOS_SerialChannel *SRNOS_DebugRefereeChannel = NULL;
static bool SRNOS_DebugRefereeInitialized = false;

static volatile uint32_t g_last_rx_ms = 0;

volatile uint32_t SRNOS_DebugRefereeRawLastRxMsDbg = 0;
volatile uint16_t SRNOS_DebugRefereeLastCmdIdDbg = 0;
volatile uint16_t SRNOS_DebugRefereeLastPayloadLenDbg = 0;
volatile uint32_t SRNOS_DebugRefereeLastCRCOkMsDbg = 0;
volatile uint32_t SRNOS_DebugRefereeCRCOkCntDbg = 0;
volatile uint32_t SRNOS_DebugRefereeCRCFailCntDbg = 0;
volatile uint32_t SRNOS_DebugRefereeLastRobotStateMsDbg = 0;

static void SRNOS_RefereeParserReset(void);
bool SRNOS_RefereeSerialConfigValid(const SRNOS_SerialConfig *config) {
 return config && config->rx_enabled && config->tx_enabled && config->baud_rate==115200u &&
     config->data_bits==8 && config->stop_bits==1 && config->parity==SRNOS_SERIAL_PARITY_NONE;
}
bool SRNOS_RefereeBindChannel(SRNOS_SerialChannel *channel) {
 const SRNOS_SerialConfig *cfg=SRNOS_SerialGetConfig(channel);
 if(!SRNOS_RefereeSerialConfigValid(cfg)||SRNOS_DebugRefereeInitialized||(SRNOS_DebugRefereeChannel&&SRNOS_DebugRefereeChannel!=channel))return false;
 if(SRNOS_SerialClaim(channel,&SRNOS_DebugRefereeChannel)!=SRNOS_SERIAL_OK)return false;
 SRNOS_DebugRefereeChannel=channel;return SRNOS_RefereeTxBindChannel(channel);
}
SRNOS_SerialChannel *SRNOS_RefereeGetBoundChannel(void){return SRNOS_DebugRefereeChannel;}

bool SRNOS_RefereeInit(void)
{
  if (SRNOS_DebugRefereeChannel == NULL || SRNOS_DebugRefereeInitialized) {
    return false;
  }
  g_last_rx_ms = 0;
  memset(g_wire_length, 0, sizeof(g_wire_length));
  memset(g_updated_ms, 0, sizeof(g_updated_ms));
  g_event_write_seq = 0;
  memset(g_event_ring, 0, sizeof(g_event_ring));
  memset(&g_snapshot, 0, sizeof(g_snapshot));
  SRNOS_RefereeParserReset();
  SRNOS_DebugRefereeInitialized = true;
  return true;
}

bool SRNOS_RefereeReceiverReady(void) { return SRNOS_DebugRefereeInitialized; }

// ================================ Section E: Protocol parse state machine ================================
typedef enum {
  SRNOS_REFEREE_PARSE_WAIT_SOF = 0,
  SRNOS_REFEREE_PARSE_READ_HEADER,
  SRNOS_REFEREE_PARSE_READ_CMDID,
  SRNOS_REFEREE_PARSE_READ_DATA,
  SRNOS_REFEREE_PARSE_READ_CRC16
} SRNOS_RefereeParseState;

static SRNOS_RefereeParseState g_parse_state = SRNOS_REFEREE_PARSE_WAIT_SOF;
static uint16_t g_expected_data_len = 0;
static uint16_t g_frame_idx = 0;
static uint16_t g_cmd_id = 0;
static uint8_t g_frame_buf[SRNOS_REFEREE_FRAME_BUF_SIZE];

static void SRNOS_RefereeParserReset(void)
{
  g_parse_state = SRNOS_REFEREE_PARSE_WAIT_SOF;
  g_expected_data_len = 0;
  g_frame_idx = 0;
  g_cmd_id = 0;
}

static void SRNOS_RefereeDispatch(uint16_t cmd_id, const uint8_t *payload, uint16_t len);

static void SRNOS_RefereeParseByte(uint8_t b)
{
  switch (g_parse_state) {
    case SRNOS_REFEREE_PARSE_WAIT_SOF:
      if (b == SRNOS_REFEREE_SOF) {
        g_frame_idx = 0;
        g_frame_buf[g_frame_idx++] = b;
        g_parse_state = SRNOS_REFEREE_PARSE_READ_HEADER;
      }
      break;

    case SRNOS_REFEREE_PARSE_READ_HEADER:
      g_frame_buf[g_frame_idx++] = b;
      if (g_frame_idx == SRNOS_REFEREE_HEADER_LEN) {
        if (!SRNOS_RefereeCrc8VerifyHeader(g_frame_buf)) {
          SRNOS_RefereeParserReset();
          break;
        }
        g_expected_data_len = (uint16_t)(g_frame_buf[1] | (g_frame_buf[2] << 8));
        if (g_expected_data_len > SRNOS_REFEREE_MAX_DATA_LEN) {
          SRNOS_RefereeParserReset();
          break;
        }
        g_parse_state = SRNOS_REFEREE_PARSE_READ_CMDID;
      }
      break;

    case SRNOS_REFEREE_PARSE_READ_CMDID:
      g_frame_buf[g_frame_idx++] = b;
      if (g_frame_idx == (SRNOS_REFEREE_HEADER_LEN + SRNOS_REFEREE_CMDID_LEN)) {
        g_cmd_id = (uint16_t)(g_frame_buf[5] | (g_frame_buf[6] << 8));
        if (g_expected_data_len == 0) {
          g_parse_state = SRNOS_REFEREE_PARSE_READ_CRC16;
        } else {
          g_parse_state = SRNOS_REFEREE_PARSE_READ_DATA;
        }
      }
      break;

    case SRNOS_REFEREE_PARSE_READ_DATA:
      g_frame_buf[g_frame_idx++] = b;
      if (g_frame_idx == (SRNOS_REFEREE_HEADER_LEN + SRNOS_REFEREE_CMDID_LEN + g_expected_data_len)) {
        g_parse_state = SRNOS_REFEREE_PARSE_READ_CRC16;
      }
      break;

    case SRNOS_REFEREE_PARSE_READ_CRC16:
      g_frame_buf[g_frame_idx++] = b;
      if (g_frame_idx == (SRNOS_REFEREE_HEADER_LEN + SRNOS_REFEREE_CMDID_LEN + g_expected_data_len + SRNOS_REFEREE_CRC16_LEN)) {
        if (SRNOS_RefereeCrc16VerifyFrame(g_frame_buf, g_frame_idx)) {
          SRNOS_DebugRefereeCRCOkCntDbg++;
          SRNOS_DebugRefereeLastCmdIdDbg = g_cmd_id;
          SRNOS_DebugRefereeLastPayloadLenDbg = g_expected_data_len;
          SRNOS_DebugRefereeLastCRCOkMsDbg = g_last_rx_ms;
          const uint8_t *payload = &g_frame_buf[SRNOS_REFEREE_HEADER_LEN + SRNOS_REFEREE_CMDID_LEN];
          SRNOS_RefereeDispatch(g_cmd_id, payload, g_expected_data_len);
        } else {
          SRNOS_DebugRefereeCRCFailCntDbg++;
        }
        SRNOS_RefereeParserReset();
      }
      break;

    default:
      SRNOS_RefereeParserReset();
      break;
  }
}

static void SRNOS_RefereeParseBytes(const uint8_t *data, uint16_t len)
{
  for (uint16_t i = 0; i < len; ++i) {
    SRNOS_RefereeParseByte(data[i]);
  }
}

void SRNOS_RefereeFeed(const uint8_t *data,size_t size,uint32_t timestamp_ms) {
 if(!SRNOS_DebugRefereeInitialized||!data)return;
 __atomic_store_n(&g_last_rx_ms, timestamp_ms, __ATOMIC_RELAXED);
 SRNOS_DebugRefereeRawLastRxMsDbg=timestamp_ms;
 while(size){uint16_t n=(uint16_t)(size>UINT16_MAX?UINT16_MAX:size);SRNOS_RefereeParseBytes(data,n);data+=n;size-=n;}
}

void SRNOS_RefereePoll(void) {
 uint8_t tmp[128];size_t got;
 for(unsigned budget=0;budget<8;budget++) {
  if(SRNOS_SerialRead(SRNOS_DebugRefereeChannel,tmp,sizeof(tmp),&got,0)!=SRNOS_SERIAL_OK)break;
  SRNOS_RefereeFeed(tmp,got,SRNOS_RefereeNowMs());
 }
}

// Called inside the same critical section as the latest-value update.
static void SRNOS_RefereePushEvent(uint16_t cmd_id, uint16_t len)
{
  const uint32_t seq = ++g_event_write_seq;
  SRNOS_RefereeEvent *event = &g_event_ring[(seq - 1u) & (SRNOS_REFEREE_EVENT_RING_SIZE - 1u)];
  *event = (SRNOS_RefereeEvent){ .seq = seq, .rx_tick_ms = g_last_rx_ms, .cmd_id = cmd_id, .payload_length = len };
  if (cmd_id == SRNOS_REFEREE_CMD_ROBOT_HURT) {
    if (len == sizeof(SRNOS_RefereeRobotHurt2027))
      event->data.robot_hurt_2027 = g_extended.RobotHurt2027;
    else
      event->data.robot_hurt = g_snapshot.robot_hurt;
  } else {
    event->data.shoot_data = g_snapshot.shoot_data;
  }
}

static void SRNOS_RefereeDispatch(uint16_t cmd_id, const uint8_t *payload, uint16_t len)
{
  for (size_t i = 0; i < SRNOS_ARRAY_COUNT(g_messages); ++i) {
    const SRNOS_RefereeMessage *msg = &g_messages[i];
    if (msg->cmd_id != cmd_id) continue;
    const bool interactive = cmd_id == SRNOS_REFEREE_CMD_ROBOT_INTERACTIVE_DATA;
    void *extended = NULL;
    if (interactive) {
      if (len < sizeof(SRNOS_RefereeInteractiveHeader) ||
          len > sizeof(SRNOS_RefereeInteractiveHeader) + sizeof(g_snapshot.robot_interactive.user_data)) return;
    } else if (len != msg->size) {
#define SRNOS_REFEREE_MATCH(name, cmd) \
      if (cmd_id == SRNOS_REFEREE_CMD_##cmd && len == sizeof(g_extended.name)) extended = &g_extended.name;
      SRNOS_REFEREE_LAYOUTS(SRNOS_REFEREE_MATCH)
#undef SRNOS_REFEREE_MATCH
      /* 2026 V2 command summary and detailed tables disagree. Copy only
       * documented fields, never infer an ID from a missing sender suffix. */
      if (!extended && !(cmd_id == SRNOS_REFEREE_CMD_ROBOT_POS && len == 16) &&
          !(cmd_id == SRNOS_REFEREE_CMD_MAP_COMMAND && len == 15) &&
          !(cmd_id == SRNOS_REFEREE_CMD_PATH_DATA && len == 103)) return;
    }

    taskENTER_CRITICAL();
    g_wire_length[i] = (uint8_t)len;
    if (extended) memcpy(extended, payload, len);
    if (interactive) {
      SRNOS_RefereeInteractiveData *out = &g_snapshot.robot_interactive;
      SRNOS_RefereeInteractiveHeader header;
      memcpy(&header, payload, sizeof(header));
      size_t size = len - sizeof(header);
      if (size > sizeof(out->user_data)) size = sizeof(out->user_data);
      out->data_cmd_id = header.data_cmd_id;
      out->sender_id = header.sender_id;
      out->receiver_id = header.receiver_id;
      out->user_data_len = (uint16_t)size;
      memcpy(out->user_data, payload + sizeof(header), size);
      memset(out->user_data + size, 0, sizeof(out->user_data) - size);
    } else {
      uint8_t *dst = (uint8_t *)&g_snapshot + msg->offset;
      if (len < msg->size) memset(dst + len, 0, msg->size - len);
      memcpy(dst, payload, len < msg->size ? len : msg->size);
      if (cmd_id == SRNOS_REFEREE_CMD_ROBOT_STATE && len == 17) {
        /* The four-byte projectile speed sits BEFORE the supply bits. */
        dst[12] = payload[16];
      } else if (cmd_id == SRNOS_REFEREE_CMD_GAME_ROBOT_HP && len >= 20) {
        g_snapshot.game_robot_hp.reserved = 0;
        if (len == 24) {
          /* R/B are fixed map sides, not ownership. */
          g_snapshot.game_robot_hp.ally_2_robot_HP = 0;
          g_snapshot.game_robot_hp.ally_outpost_HP = 0;
        }
      }
    }
    g_updated_ms[i] = g_snapshot.last_rx_ms = g_last_rx_ms;
    if (cmd_id == SRNOS_REFEREE_CMD_ROBOT_STATE) {
      SRNOS_DebugRefereeLastRobotStateMsDbg = g_last_rx_ms;
    } else if (cmd_id == SRNOS_REFEREE_CMD_ROBOT_HURT || cmd_id == SRNOS_REFEREE_CMD_SHOOT_DATA) {
      SRNOS_RefereePushEvent(cmd_id, len);
    }
    taskEXIT_CRITICAL();
    return;
  }
}

static bool SRNOS_RefereeFresh(uint32_t now, uint32_t updated, SRNOS_RefereeIndex index)
{
  return updated != 0u && now - updated <= g_messages[index].timeout_ms;
}

// Caller holds the task critical section.
static bool SRNOS_RefereeOnlineAt(uint32_t now)
{
  return SRNOS_DebugRefereeInitialized &&
         SRNOS_RefereeFresh(now, g_updated_ms[SRNOS_REFEREE_INDEX_ROBOT_STATE],
                            SRNOS_REFEREE_INDEX_ROBOT_STATE);
}

uint16_t SRNOS_RefereeReadStamped(SRNOS_RefereeCmdId cmd_id, void *out,
                                  uint16_t capacity, uint32_t *received_ms)
{
  if (!out || !received_ms || cmd_id == SRNOS_REFEREE_CMD_ROBOT_INTERACTIVE_DATA) return 0;
  for (size_t i = 0; i < SRNOS_ARRAY_COUNT(g_messages); ++i) {
    const SRNOS_RefereeMessage *msg = &g_messages[i];
    if (msg->cmd_id != cmd_id) continue;
    taskENTER_CRITICAL();
    const uint32_t now = SRNOS_RefereeNowMs();
    const uint16_t len = g_wire_length[i];
    const void *src = NULL;
    if (len && len <= capacity && SRNOS_RefereeOnlineAt(now) &&
        SRNOS_RefereeFresh(now, g_updated_ms[i], (SRNOS_RefereeIndex)i)) {
      if (len <= msg->size) src = (const uint8_t *)&g_snapshot + msg->offset;
#define SRNOS_REFEREE_STAMP(name, cmd) \
      if (cmd_id == SRNOS_REFEREE_CMD_##cmd && len == sizeof(g_extended.name)) src = &g_extended.name;
      SRNOS_REFEREE_LAYOUTS(SRNOS_REFEREE_STAMP)
#undef SRNOS_REFEREE_STAMP
      if (src) {
        memcpy(out, src, len);
        *received_ms = g_updated_ms[i];
      }
    }
    taskEXIT_CRITICAL();
    return src ? len : 0;
  }
  return 0;
}

bool SRNOS_RefereeMessageValid(SRNOS_RefereeCmdId cmd_id)
{
  for (size_t i = 0; i < SRNOS_ARRAY_COUNT(g_messages); ++i) {
    if (g_messages[i].cmd_id != cmd_id) continue;
    taskENTER_CRITICAL();
    const uint32_t now = SRNOS_RefereeNowMs();
    const bool valid = SRNOS_RefereeOnlineAt(now) &&
                       SRNOS_RefereeFresh(now, g_updated_ms[i], (SRNOS_RefereeIndex)i);
    taskEXIT_CRITICAL();
    return valid;
  }
  return false;
}

// Caller holds the task critical section.
static bool SRNOS_RefereeCopyMessage(SRNOS_RefereeIndex index, uint32_t now, void *out)
{
  const SRNOS_RefereeMessage *msg = &g_messages[index];
  if (SRNOS_RefereeOnlineAt(now) && SRNOS_RefereeFresh(now, g_updated_ms[index], index)) {
    memcpy(out, (const uint8_t *)&g_snapshot + msg->offset, msg->size);
    return true;
  }
  memset(out, 0, msg->size);
  return false;
}

#define SRNOS_REFEREE_READER(name, field, cmd, timeout)                              \
  bool SRNOS_RefereeRead##name(SRNOS_Referee##name *out)                            \
  {                                                                                 \
    if (!out) return false;                                                         \
    taskENTER_CRITICAL();                                                           \
    const bool ok = SRNOS_RefereeCopyMessage(SRNOS_REFEREE_INDEX_##cmd,              \
                                             SRNOS_RefereeNowMs(), out);             \
    taskEXIT_CRITICAL();                                                            \
    return ok;                                                                      \
  }
SRNOS_REFEREE_MESSAGES(SRNOS_REFEREE_READER)
#undef SRNOS_REFEREE_READER
#undef SRNOS_REFEREE_MESSAGES

#define SRNOS_REFEREE_EXTENDED_READER(name, cmd)                                      \
  bool SRNOS_RefereeRead##name(SRNOS_Referee##name *out) {                          \
    if (!out) return false;                                                          \
    const SRNOS_RefereeIndex index = SRNOS_REFEREE_INDEX_##cmd;                     \
    taskENTER_CRITICAL();                                                            \
    const uint32_t now = SRNOS_RefereeNowMs();                                       \
    const bool ok = g_wire_length[index] == sizeof(*out) && SRNOS_RefereeOnlineAt(now) && \
                    SRNOS_RefereeFresh(now, g_updated_ms[index], index);             \
    if (ok) *out = g_extended.name;                                                  \
    taskEXIT_CRITICAL();                                                             \
    if (!ok) memset(out, 0, sizeof(*out));                                           \
    return ok;                                                                       \
  }
SRNOS_REFEREE_LAYOUTS(SRNOS_REFEREE_EXTENDED_READER)
#undef SRNOS_REFEREE_EXTENDED_READER
#undef SRNOS_REFEREE_LAYOUTS

bool SRNOS_RefereeReadPowerStatus(SRNOS_RefereePowerStatus *out)
{
  return SRNOS_RefereeReadPowerStatusTimed(out, NULL);
}

bool SRNOS_RefereeReadPowerStatusTimed(SRNOS_RefereePowerStatus *out, uint32_t *buffer_age_ms)
{
  if (buffer_age_ms) *buffer_age_ms = UINT32_MAX;
  if (!out) return false;
  *out = (SRNOS_RefereePowerStatus){0};
  taskENTER_CRITICAL();
  const uint32_t now = SRNOS_RefereeNowMs();
  const bool online = SRNOS_RefereeOnlineAt(now);
  if (online) {
    out->last_rx_ms = g_snapshot.last_rx_ms;
    out->chassis_power_limit = g_snapshot.robot_state.chassis_power_limit;
    out->gimbal_output = g_snapshot.robot_state.power_management_gimbal_output;
    out->chassis_output = g_snapshot.robot_state.power_management_chassis_output;
    out->buffer_valid = SRNOS_RefereeFresh(now, g_updated_ms[SRNOS_REFEREE_INDEX_POWER_HEAT_DATA],
                                          SRNOS_REFEREE_INDEX_POWER_HEAT_DATA);
    if (out->buffer_valid) {
      out->buffer_energy = g_snapshot.power_heat_data.buffer_energy;
      if (buffer_age_ms) *buffer_age_ms = now - g_updated_ms[SRNOS_REFEREE_INDEX_POWER_HEAT_DATA];
    }
  }
  taskEXIT_CRITICAL();
  return online;
}

void SRNOS_RefereeCaptureDebugWatch(SRNOS_RefereeDebugWatch *out)
{
  taskENTER_CRITICAL();
  const uint32_t now = SRNOS_RefereeNowMs();
  out->online = SRNOS_RefereeCopyMessage(SRNOS_REFEREE_INDEX_ROBOT_STATE, now, &out->robot_state);
  out->last_rx_ms = out->online ? g_snapshot.last_rx_ms : 0u;
  SRNOS_RefereeCopyMessage(SRNOS_REFEREE_INDEX_GAME_STATUS, now, &out->game_status);
  SRNOS_RefereeCopyMessage(SRNOS_REFEREE_INDEX_POWER_HEAT_DATA, now, &out->power_heat_data);
  SRNOS_RefereeCopyMessage(SRNOS_REFEREE_INDEX_ROBOT_HURT, now, &out->robot_hurt);
  SRNOS_RefereeCopyMessage(SRNOS_REFEREE_INDEX_SHOOT_DATA, now, &out->shoot_data);
  taskEXIT_CRITICAL();
}

void SRNOS_RefereeGetSnapshot(SRNOS_RefereeSnapshot *out)
{
  if (!out) return;
  uint32_t updated[SRNOS_REFEREE_MESSAGE_COUNT];
  taskENTER_CRITICAL();
  const uint32_t now = SRNOS_RefereeNowMs();
  const bool online = SRNOS_RefereeOnlineAt(now);
  if (online) {
    memcpy(out, &g_snapshot, sizeof(*out));
    memcpy(updated, g_updated_ms, sizeof(updated));
  }
  taskEXIT_CRITICAL();
  if (!online) {
    memset(out, 0, sizeof(*out));
    return;
  }
  for (size_t i = 0; i < SRNOS_ARRAY_COUNT(g_messages); ++i) {
    const SRNOS_RefereeMessage *msg = &g_messages[i];
    if (!SRNOS_RefereeFresh(now, updated[i], (SRNOS_RefereeIndex)i)) {
      memset((uint8_t *)out + msg->offset, 0, msg->size);
    }
  }
}

uint32_t SRNOS_RefereeEventCursorNow(void)
{
  taskENTER_CRITICAL();
  const uint32_t seq = g_event_write_seq;
  taskEXIT_CRITICAL();
  return seq;
}

bool SRNOS_RefereeEventReadNext(uint32_t *cursor, SRNOS_RefereeEvent *out, uint32_t *dropped)
{
  if (!cursor || !out) return false;
  taskENTER_CRITICAL();
  // Unsigned subtraction also covers sequence wrap for an active reader.
  const uint32_t pending = g_event_write_seq - *cursor;
  const uint32_t skipped = pending > SRNOS_REFEREE_EVENT_RING_SIZE ?
                           pending - SRNOS_REFEREE_EVENT_RING_SIZE : 0u;
  const uint32_t next = *cursor + skipped + 1u;
  const SRNOS_RefereeEvent *event = &g_event_ring[(next - 1u) & (SRNOS_REFEREE_EVENT_RING_SIZE - 1u)];
  const bool available = pending != 0u && event->seq == next;
  if (available) {
    *cursor = next;
    *out = *event;
  }
  taskEXIT_CRITICAL();
  if (dropped) *dropped = available ? skipped : 0u;
  return available;
}

bool SRNOS_RefereeIsOnline(uint32_t timeout_ms)
{
  (void)timeout_ms;
  taskENTER_CRITICAL();
  const bool online = SRNOS_RefereeOnlineAt(SRNOS_RefereeNowMs());
  taskEXIT_CRITICAL();
  return online;
}

uint32_t SRNOS_RefereeGetOverflowCnt(void)
{
  SRNOS_SerialStats stats;
  return SRNOS_SerialGetStats(SRNOS_DebugRefereeChannel,&stats)==SRNOS_SERIAL_OK?stats.rx_overflow:0;
}

uint32_t SRNOS_RefereeGetLastRxTickMs(void)
{
  return __atomic_load_n(&g_last_rx_ms, __ATOMIC_RELAXED);
}

bool SRNOS_RefereeTxSend(const uint8_t *data,uint16_t len) {return SRNOS_RefereeTransmit(data,len,0);}
