#pragma once

#include "esp_err.h"
#include <stddef.h>

esp_err_t obd_ble_start(void);
esp_err_t obd_ble_get_address(char *buffer, size_t capacity);
esp_err_t obd_ble_set_address(const char *address);
