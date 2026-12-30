#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "telemetry_model.h"

typedef enum {
    OBD_REPLY_DATA,
    OBD_REPLY_NO_DATA,
    OBD_REPLY_BUS_ERROR,
    OBD_REPLY_INVALID,
} obd_reply_t;

obd_reply_t obd_parse_pid(const char *response, uint8_t pid, uint8_t *bytes, unsigned expected_bytes);
bool obd_decode_signal(uint8_t pid, const uint8_t *bytes, telemetry_signal_id_t *signal, float *value);
bool obd_pid_supported(uint32_t bitmap, uint8_t base_pid, uint8_t pid);
