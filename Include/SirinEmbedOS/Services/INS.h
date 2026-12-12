#ifndef SRNOS_SERVICES_INS_H
#define SRNOS_SERVICES_INS_H
#include "SirinEmbedOS/Devices/Sensors.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Startup-only: q rotates BOARD vectors into ROBOT axes. Board mounting is
 * fixed privately; only this installation rotation is application-owned. */
typedef struct {
    bool enabled; /* false keeps sampling/heating, e.g. SensorBringUp. */
    float board_to_robot_wxyz[4];
    bool wait_for_thermal_ready; /* Wait up to 60 s before observing stillness. */
    float lsm_yaw_weight; /* 0..1, gyro projection on world up after blending. */
    float lsm_static_gyro_limit_rad_s; /* 0.001..1, per axis during static calibration. */
} SRNOS_INSConfig;
typedef enum {
    SRNOS_INS_DISABLED, SRNOS_INS_PROBING, SRNOS_INS_WARMUP,
    SRNOS_INS_OBSERVING, SRNOS_INS_CONVERGING, SRNOS_INS_RUNNING,
    SRNOS_INS_DEGRADED, SRNOS_INS_OFFLINE, SRNOS_INS_FATAL
} SRNOS_INSPhase;
enum {
    SRNOS_INS_VALID=1u, SRNOS_INS_PREDICTED=2u,
    SRNOS_INS_SINGLE=4u, SRNOS_INS_TIME_SKEW=8u,
    SRNOS_INS_THERMAL_PENDING=16u, SRNOS_INS_WARMUP_TIMEOUT=32u,
    SRNOS_INS_HEATER_PROTECTION=64u, SRNOS_INS_HEATER_FAULT=128u,
    SRNOS_INS_UNCALIBRATED=256u, SRNOS_INS_RELATIVE_HEADING=512u
};
typedef struct {
    uint32_t sequence, epoch, flags;
    uint64_t attitude_us, published_us;
    uint32_t input_sequence[2], input_age_us[2];
    uint8_t source_mask, new_sample_mask;
    float weights[2]; /* BMI/LSM base blend for accel and gyro perpendicular to world up. */
    /* Hamilton w,x,y,z: ROBOT -> WORLD, WORLD Z up. Euler radians, Rz*Ry*Rx.
     * Yaw starts at zero, is not an absolute heading; quaternion authoritative
     * near Euler pitch +/- pi/2. Acceleration is specific force INCLUDING g. */
    float quaternion_wxyz[4], euler_rad[3];
    float accel_m_s2[3], gyro_rad_s[3];
} SRNOS_INSAttitude;
typedef struct {
    SRNOS_INSPhase phase;
    uint32_t flags, epoch;
    uint8_t healthy_imu_mask;
    bool calibrated, absolute_heading;
    uint8_t calibrated_imu_mask;
    bool calibration_load_pending;
    uint64_t updated_us;
    uint32_t cycles, publications, dual_cycles, single_cycles, predicted_cycles;
    uint32_t missing_cycles, recoveries, missed_deadlines;
    uint32_t max_execution_us, max_period_us, max_input_skew_us, max_copy_us;
    SRNOS_HeaterStatus heater;
    SRNOS_SensorState sensors[SRNOS_SENSOR_COUNT];
} SRNOS_INSStatus;
typedef struct {
    SRNOS_INSAttitude attitude;
    SRNOS_INSStatus status;
    /* SI vectors below are ROBOT axes; raw integers remain SENSOR axes.
     * Per-device sequence/time remains the actual source publication, not the
     * 1 kHz INS clock. This is coherent storage, not simultaneous acquisition. */
    SRNOS_IMUSample imu[2];
    SRNOS_MagneticSample magnetic;
    SRNOS_PressureSample pressure;
} SRNOS_INSSnapshot;
/* Non-consuming task-context copies. true means a valid output pointer, NOT
 * that attitude is ready: test SRNOS_INS_VALID. Each consumer tracks sequence
 * and epoch independently. No mutable internal pointers are exported. */
bool SRNOS_INSGetSnapshot(SRNOS_INSSnapshot *out);
bool SRNOS_INSGetAttitude(SRNOS_INSAttitude *out);
bool SRNOS_INSGetStatus(SRNOS_INSStatus *out);

typedef enum {
    SRNOS_INS_SOURCE_LOCAL = 0,
    SRNOS_INS_SOURCE_ROUTER = 1
} SRNOS_INSSource;
typedef struct {
    uint16_t period_ms; /* 1..10, requested Router publication interval. */
    uint16_t max_age_ms; /* period_ms..50, complete remote attitude expiry. */
} SRNOS_INSRemoteConfig;
typedef struct {
    bool configured, clock_synchronized, valid;
    uint16_t period_ms, max_age_ms;
    SRNOS_INSPhase phase;
    uint32_t epoch, source_epoch, sequence, generation;
    uint64_t session, source_attitude_us, source_published_us, received_us;
    uint32_t age_us, uncertainty_us, packet_crc;
    uint32_t received_samples, rejected_samples, reset_count, time_clamps;
} SRNOS_INSRemoteStatus;
/* Startup only, after declaring a MASTER RouterLink and before configuration
 * freezes. Copies the request; an identical repeated request is idempotent.
 * Does not enable local fusion or change local sensor/heater configuration. */
bool SRNOS_INSConfigureRemote(const SRNOS_INSRemoteConfig *config);
/* LOCAL is exactly GetAttitude. ROUTER is a non-consuming copy with the same
 * units, axes, fields and VALID check. Router installation rotation is already
 * applied; the master's local installation rotation is not applied again.
 * ROUTER time fields are estimates in the master's TimeUs domain, available
 * only with a synchronized link clock. A slightly future estimate within the
 * reported uncertainty and max_age budget is clamped to receive time. Original Router times are
 * retained in RemoteStatus. epoch is a local proxy epoch: new sessions or a
 * changed source epoch advance it. Source sequence is preserved, so decimation
 * is visible. Outside MASTER, a ROUTER read returns false. Unready configured data
 * returns true with VALID cleared. Existing Snapshot/Status getters stay LOCAL. */
bool SRNOS_INSGetAttitudeFrom(SRNOS_INSSource source, SRNOS_INSAttitude *out);
/* Receiver diagnostics only. age_us=UINT32_MAX if time cannot be mapped.
 * clock_synchronized describes the latest packet's mapping; valid also checks
 * current local age. packet_crc is CRC-32 of the original complete 104 B wire
 * record before translating time or epoch. Uncertainty is an estimate, not a
 * hardware-proven bound. No raw IMU/heater/full INSSnapshot is synthesized. */
bool SRNOS_INSGetRemoteStatus(SRNOS_INSRemoteStatus *out);
#ifdef __cplusplus
}
#endif
#endif
