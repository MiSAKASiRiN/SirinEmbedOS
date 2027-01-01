#ifndef SRNOS_ROBOT_HEALTH_H
#define SRNOS_ROBOT_HEALTH_H
#include "SirinEmbedOS/Services/SirinDiag.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SRNOS_ROBOT_DEVICE_MAX 24u
#define SRNOS_ROBOT_DOMAIN_MAX 4u
#define SRNOS_ROBOT_GATE_MAX 8u
#define SRNOS_ROBOT_CORE_BYTES 464u
#define SRNOS_ROBOT_FRAME_BYTES 992u
#define SRNOS_ROBOT_PROFILE_MAX 16384u
#define SRNOS_ROBOT_PORT 32107u

typedef struct {
    const char *json;
    uint16_t length;
    uint8_t device_count, domain_count;
} SRNOS_RobotProfile;

typedef enum {
    SRNOS_ROBOT_UNKNOWN, SRNOS_ROBOT_UNSEEN, SRNOS_ROBOT_ONLINE,
    SRNOS_ROBOT_OFFLINE, SRNOS_ROBOT_DISABLED
} SRNOS_RobotPresence;
enum {
    SRNOS_ROBOT_FRESH = 1, SRNOS_ROBOT_VALID = 2, SRNOS_ROBOT_FAULT = 4,
    SRNOS_ROBOT_DRIVE_KNOWN = 8, SRNOS_ROBOT_DRIVE_ON = 16,
    SRNOS_ROBOT_FRESH_KNOWN = 32, SRNOS_ROBOT_VALID_KNOWN = 64
};
typedef struct {
    uint8_t presence, flags;
    uint16_t code; /* Device-specific feedback/error code. */
    uint32_t age_ms; /* UINT32_MAX when no valid time is available. */
} SRNOS_RobotDevice;

typedef enum {
    SRNOS_ROBOT_GATE_UNKNOWN, SRNOS_ROBOT_PASS, SRNOS_ROBOT_FAIL,
    SRNOS_ROBOT_PENDING, SRNOS_ROBOT_BYPASSED, SRNOS_ROBOT_NA
} SRNOS_RobotGate;
enum {
    SRNOS_ROBOT_REQUESTED = 1, SRNOS_ROBOT_PERMITTED = 2, SRNOS_ROBOT_ARMED = 4,
    SRNOS_ROBOT_READY = 8, SRNOS_ROBOT_OUTPUT = 16, SRNOS_ROBOT_CONFIRMED = 32
};
typedef struct {
    uint8_t known, state, phase, owner; /* Unknown bits must never imply OFF. */
    uint32_t inhibit, fault, warning; /* Application-owned masks. */
    uint8_t gates[SRNOS_ROBOT_GATE_MAX]; /* In descriptor order. */
} SRNOS_RobotDomain;

/* Startup only. Replaces DiagRegister. JSON and catalog are immutable and must
 * live for the firmware lifetime. Generate the profile with RobotProfile.cmake. */
SRNOS_SirinLinkResult SRNOS_RobotRegister(SRNOS_SirinLinkRegistration *registration,
    const SRNOS_DiagConfig *catalog, const SRNOS_RobotProfile *profile);
/* Task only, slots are zero-based profile indexes. Each slot has a single
 * producer. Copies only; no transport, allocation, logging or control actions.
 * Refresh active observations at least every 100 ms. */
void SRNOS_RobotReportDevice(unsigned slot, uint32_t now_ms, const SRNOS_RobotDevice *device);
void SRNOS_RobotReportDomain(unsigned slot, uint32_t now_ms, const SRNOS_RobotDomain *domain);
/* One monitor task only, normally 20 Hz. Publishes TCP snapshot first.
 * A zero source_port omits UDP. Otherwise use an existing application UDP
 * socket and a four-byte IPv4 address. No retries or waits on a full queue. */
void SRNOS_RobotPublish(uint16_t source_port, const uint8_t peer[4]);
#ifdef __cplusplus
}
#endif
#endif
