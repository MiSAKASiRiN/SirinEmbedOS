#pragma once
#include <stddef.h>
#include <stdint.h>
void SRNOS_DiagResetSession(void);
void SRNOS_DiagPoll(uint32_t now_ms);
typedef uint16_t (*SRNOS_DiagRobotReader)(uint8_t kind, uint16_t cursor, uint16_t limit,
                                         uint8_t *data, size_t cap, size_t *length, uint8_t *flags);
void SRNOS_DiagInstallRobotReader(SRNOS_DiagRobotReader reader);
