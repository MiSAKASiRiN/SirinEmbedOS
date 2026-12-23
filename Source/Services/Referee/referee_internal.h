#pragma once
#include "SirinEmbedOS/Services/Referee/Receiver/RefereeReceiver.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SRNOS_REFEREE_WORKER_STACK_BYTES 3072u
#define SRNOS_REFEREE_WORKER_RESERVE_BYTES 1024u

bool SRNOS_RefereeSerialConfigValid(const SRNOS_SerialConfig *config);
uint32_t SRNOS_RefereeHeapBudget(bool enabled);
void SRNOS_RefereeCaptureDebugWatch(SRNOS_RefereeDebugWatch *out);

#ifdef __cplusplus
}
#endif
