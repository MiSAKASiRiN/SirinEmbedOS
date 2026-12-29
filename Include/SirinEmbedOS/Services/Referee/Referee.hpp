#pragma once
#include "SirinEmbedOS/Services/Referee/referee.h"

namespace SRNOS::Referee {
inline bool Online() { return SRNOS_RefereeIsOnline(0); }
inline bool MessageValid(SRNOS_RefereeCmdId id) { return SRNOS_RefereeMessageValid(id); }
inline bool RobotStateValid() { return MessageValid(SRNOS_REFEREE_CMD_ROBOT_STATE); }
inline bool PowerHeatDataValid() { return MessageValid(SRNOS_REFEREE_CMD_POWER_HEAT_DATA); }

// The optional flag belongs to the returned value, even if the next frame
// arrives immediately afterwards. Invalid values are zero-initialized.
#define SRNOS_REFEREE_VALUE_READER(Name)                              \
    inline SRNOS_Referee##Name Name(bool *valid = nullptr) {          \
        SRNOS_Referee##Name value;                                   \
        const bool ok = SRNOS_RefereeRead##Name(&value);             \
        if (valid) *valid = ok;                                      \
        return value;                                                \
    }

SRNOS_REFEREE_VALUE_READER(GameStatus)
SRNOS_REFEREE_VALUE_READER(GameResult)
SRNOS_REFEREE_VALUE_READER(GameRobotHp)
SRNOS_REFEREE_VALUE_READER(EventData)
SRNOS_REFEREE_VALUE_READER(RefereeWarning)
SRNOS_REFEREE_VALUE_READER(DartInfo)
SRNOS_REFEREE_VALUE_READER(RobotState)
SRNOS_REFEREE_VALUE_READER(PowerHeatData)
SRNOS_REFEREE_VALUE_READER(RobotPos)
SRNOS_REFEREE_VALUE_READER(Buff)
SRNOS_REFEREE_VALUE_READER(RobotHurt)
SRNOS_REFEREE_VALUE_READER(ShootData)
SRNOS_REFEREE_VALUE_READER(BulletRemaining)
SRNOS_REFEREE_VALUE_READER(RfidStatus)
SRNOS_REFEREE_VALUE_READER(DartClientCmd)
SRNOS_REFEREE_VALUE_READER(GroundRobotPosition)
SRNOS_REFEREE_VALUE_READER(RadarMarkData)
SRNOS_REFEREE_VALUE_READER(SentryInfo)
SRNOS_REFEREE_VALUE_READER(RadarInfo)
SRNOS_REFEREE_VALUE_READER(InteractiveData)
SRNOS_REFEREE_VALUE_READER(MapCommand)
SRNOS_REFEREE_VALUE_READER(RadarMapData)
SRNOS_REFEREE_VALUE_READER(PathData)
SRNOS_REFEREE_VALUE_READER(RobotMapData)
SRNOS_REFEREE_VALUE_READER(PowerStatus)
SRNOS_REFEREE_VALUE_READER(GameRobotHp2026)
SRNOS_REFEREE_VALUE_READER(GameRobotHp2027)
SRNOS_REFEREE_VALUE_READER(EventData2027)
SRNOS_REFEREE_VALUE_READER(RobotState2027)
SRNOS_REFEREE_VALUE_READER(Buff2027)
SRNOS_REFEREE_VALUE_READER(RobotHurt2027)
SRNOS_REFEREE_VALUE_READER(RfidStatus2027)
SRNOS_REFEREE_VALUE_READER(SentryInfo2027)
SRNOS_REFEREE_VALUE_READER(RadarInfo2027)
SRNOS_REFEREE_VALUE_READER(RadarMapData2027)
#undef SRNOS_REFEREE_VALUE_READER

inline uint16_t CurrentHP(bool *valid = nullptr) { return RobotState(valid).current_HP; }
inline uint16_t ChassisPowerLimit(bool *valid = nullptr) { return RobotState(valid).chassis_power_limit; }
inline bool GimbalPowerEnabled(bool *valid = nullptr) { return RobotState(valid).power_management_gimbal_output; }
inline uint16_t CoolingValue(bool *valid = nullptr) { return RobotState(valid).shooter_barrel_cooling_value; }
inline uint16_t BufferEnergy(bool *valid = nullptr) { return PowerHeatData(valid).buffer_energy; }
inline uint16_t ShooterHeat17mm(bool *valid = nullptr) { return PowerHeatData(valid).shooter_17mm_1_barrel_heat; }
inline uint8_t GameProgress(bool *valid = nullptr) { return GameStatus(valid).game_progress; }
} // namespace SRNOS::Referee
