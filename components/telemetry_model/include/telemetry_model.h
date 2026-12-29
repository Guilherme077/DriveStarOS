#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef enum{
    TEL_SIGNAL_RPM,
    TEL_SIGNAL_AMBIENT_TEMPERATURE,
    TEL_SIGNAL_COOLANT_TEMPERATURE,
    TEL_SIGNAL_OBD_SPEED,
    TEL_SIGNAL_GPS_SPEED,
    TEL_SIGNAL_COUNT,
} telemetry_signal_id_t;

typedef enum{
    TEL_STATUS_VALID,
    TEL_STATUS_MISSING,
    TEL_STATUS_INVALID,
    TEL_STATUS_STALE,
    TEL_STATUS_UNSUPPORTED,
} telemetry_status_t;

typedef enum{
    TEL_SOURCE_OBD,
    TEL_SOURCE_GPS,
} telemetry_source_t;

typedef struct{
    telemetry_signal_id_t signal;
    telemetry_source_t source;
    telemetry_status_t status;
    float value;
    int64_t monotonic_time_us;
} telemetry_observation_t;

typedef struct{
    int sequence_number;
    int64_t monotonic_time_us;
    telemetry_observation_t observations[TEL_SIGNAL_COUNT];
} telemetry_snapshot_t;

telemetry_snapshot_t telemetry_snapshot_init(void);

bool telemetry_snapshot_apply_observation(telemetry_snapshot_t *snapshot, const telemetry_observation_t *observation);

bool telemetry_observation_has_value(const telemetry_observation_t *observation);

bool telemetry_model_start(void);

bool telemetry_model_submit(const telemetry_observation_t *observation);

bool telemetry_model_get_snapshot(telemetry_snapshot_t *out);

bool telemetry_snapshot_mark_stale(telemetry_snapshot_t *snapshot, telemetry_signal_id_t signal, int64_t now_us, int64_t max_age_us);