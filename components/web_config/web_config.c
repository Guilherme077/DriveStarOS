#include "web_config.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "nvs_flash.h"
#include "obd_ble.h"
#include "sdkconfig.h"
#include "telemetry_model.h"

static const char *TAG = "web_config";
static bool s_started;
static httpd_handle_t s_http_server;
static uint32_t s_flash_bytes;
static uint32_t s_app_partition_bytes;
static uint32_t s_app_image_bytes;
static int64_t s_previous_cpu_sample_us;
static uint64_t s_previous_idle_us[2];
static int s_cpu_percent[2] = {-1, -1};
extern const char index_html_start[] asm("_binary_index_html_start");

static const char s_mac_placeholder[] = "{{OBD_MAC}}";

static esp_err_t settings_get(httpd_req_t *request)
{
    char address[18] = {0};
    esp_err_t error = obd_ble_get_address(address, sizeof(address));
    if (error != ESP_OK) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Falha ao ler o endereço OBD");
        return ESP_FAIL;
    }
    const char *placeholder = strstr(index_html_start, s_mac_placeholder);
    if (placeholder == NULL) {
        ESP_LOGE(TAG, "Embedded settings page is missing the MAC placeholder");
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Falha ao carregar a página");
        return ESP_FAIL;
    }

    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");

    error = httpd_resp_send_chunk(request, index_html_start,
                                  placeholder - index_html_start);
    if (error != ESP_OK) return error;
    if (address[0] != '\0') {
        error = httpd_resp_send_chunk(request, address, strlen(address));
        if (error != ESP_OK) return error;
    }
    const char *suffix = placeholder + sizeof(s_mac_placeholder) - 1;
    error = httpd_resp_send_chunk(request, suffix, strlen(suffix));
    if (error != ESP_OK) return error;
    return httpd_resp_send_chunk(request, NULL, 0);
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static esp_err_t settings_post(httpd_req_t *request)
{
    if (request->content_len < 4 || request->content_len > 80) {
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Tamanho de formulário inválido");
        return ESP_FAIL;
    }
    char body[81];
    int received = 0;
    while (received < request->content_len) {
        int count = httpd_req_recv(request, body + received,
                                   request->content_len - received);
        if (count <= 0) return ESP_FAIL;
        received += count;
    }
    body[received] = '\0';
    if (strncmp(body, "mac=", 4) != 0) {
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Endereço MAC ausente");
        return ESP_FAIL;
    }
    char address[18];
    size_t used = 0;
    for (const char *p = body + 4; *p && *p != '&'; ++p) {
        int value = (unsigned char)*p;
        if (*p == '%') {
            if (!p[1] || !p[2] || hex_digit(p[1]) < 0 || hex_digit(p[2]) < 0) {
                httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Codificação inválida");
                return ESP_FAIL;
            }
            value = (hex_digit(p[1]) << 4) | hex_digit(p[2]);
            p += 2;
        }
        if (used + 1 >= sizeof(address)) {
            httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Tamanho de MAC inválido");
            return ESP_FAIL;
        }
        address[used++] = value;
    }
    address[used] = '\0';
    esp_err_t error = obd_ble_set_address(address);
    if (error != ESP_OK) {
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Endereço BLE inválido");
        return ESP_FAIL;
    }
    httpd_resp_set_status(request, "303 See Other");
    httpd_resp_set_hdr(request, "Location", "/");
    return httpd_resp_send(request, NULL, 0);
}

static const httpd_uri_t s_settings_get = {
    .uri = "/", .method = HTTP_GET, .handler = settings_get,
};
static const httpd_uri_t s_settings_post = {
    .uri = "/obd/mac", .method = HTTP_POST, .handler = settings_post,
};

static void wifi_event_handler(void *argument, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)argument;
    (void)event_base;
    (void)event_data;

    if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        ESP_LOGI(TAG, "Station connected to local AP");
    } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        ESP_LOGI(TAG, "Station disconnected from local AP");
    }
}

static const char *status_name(telemetry_status_t status)
{
    switch (status) {
    case TEL_STATUS_VALID: return "valid";
    case TEL_STATUS_MISSING: return "missing";
    case TEL_STATUS_INVALID: return "invalid";
    case TEL_STATUS_STALE: return "stale";
    case TEL_STATUS_UNSUPPORTED: return "unsupported";
    default: return "invalid";
    }
}

static esp_err_t telemetry_get(httpd_req_t *request)
{
    telemetry_snapshot_t snapshot;
    if (!telemetry_model_get_snapshot(&snapshot)) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Dados indisponíveis");
        return ESP_FAIL;
    }

    const telemetry_observation_t *rpm = &snapshot.observations[TEL_SIGNAL_RPM];
    const telemetry_observation_t *speed_obd = &snapshot.observations[TEL_SIGNAL_OBD_SPEED];
    const telemetry_observation_t *temp_engine = &snapshot.observations[TEL_SIGNAL_COOLANT_TEMPERATURE];
    const telemetry_observation_t *temp_air = &snapshot.observations[TEL_SIGNAL_AMBIENT_TEMPERATURE];

    char valueRPM[24];
    if (telemetry_observation_has_value(rpm)) {
        snprintf(valueRPM, sizeof(valueRPM), "%.2f", (double)rpm->value);
    } else {
        strcpy(valueRPM, "null");
    }
    char valueSpeedOBD[24];
    if (telemetry_observation_has_value(speed_obd)) {
        snprintf(valueSpeedOBD, sizeof(valueSpeedOBD), "%.2f", (double)speed_obd->value);
    } else {
        strcpy(valueSpeedOBD, "null");
    }
    char valueTempEngine[24];
    if (telemetry_observation_has_value(temp_engine)) {
        snprintf(valueTempEngine, sizeof(valueTempEngine), "%.2f", (double)temp_engine->value);
    } else {
        strcpy(valueTempEngine, "null");
    }
    char valueTempAir[24];
    if (telemetry_observation_has_value(temp_air)) {
        snprintf(valueTempAir, sizeof(valueTempAir), "%.2f", (double)temp_air->value);
    } else {
        strcpy(valueTempAir, "null");
    }

    char json[512];
    int length = snprintf(json, sizeof(json),
                          "{\"rpm\":{\"status\":\"%s\",\"value\":%s}, \"obd_speed\":{\"status\":\"%s\",\"value\":%s}, \"coolant_temperature\":{\"status\":\"%s\",\"value\":%s}, \"ambient_temperature\":{\"status\":\"%s\",\"value\":%s}}",
                          status_name(rpm->status), valueRPM, status_name(speed_obd->status), valueSpeedOBD, status_name(temp_engine->status), valueTempEngine, status_name(temp_air->status), valueTempAir);
    if (length < 0 || (size_t)length >= sizeof(json)) {
        return ESP_FAIL;
    }

    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, json, length);
}

static const httpd_uri_t s_telemetry_get = {
    .uri = "/api/telemetry",
    .method = HTTP_GET,
    .handler = telemetry_get,
};

static void load_flash_metrics(void)
{
    if (esp_flash_get_size(NULL, &s_flash_bytes) != ESP_OK) {
        ESP_LOGW(TAG, "Could not read flash size");
    }

    const esp_partition_t *partition = esp_ota_get_running_partition();
    if (partition == NULL) {
        ESP_LOGW(TAG, "Could not identify running app partition");
        return;
    }
    s_app_partition_bytes = partition->size;
    esp_partition_pos_t position = {
        .offset = partition->address,
        .size = partition->size,
    };
    esp_image_metadata_t metadata;
    if (esp_image_get_metadata(&position, &metadata) == ESP_OK) {
        s_app_image_bytes = metadata.image_len;
    } else {
        ESP_LOGW(TAG, "Could not read running app image size");
    }
}

static void sample_cpu_usage(int64_t now_us)
{
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && !CONFIG_FREERTOS_SMP
    if (s_previous_cpu_sample_us != 0 && now_us - s_previous_cpu_sample_us < 1000000) {
        return;
    }
    uint64_t idle_us[2] = {
        ulTaskGetIdleRunTimeCounterForCore(0),
        ulTaskGetIdleRunTimeCounterForCore(1),
    };
    if (s_previous_cpu_sample_us != 0 && now_us > s_previous_cpu_sample_us) {
        uint64_t elapsed_us = now_us - s_previous_cpu_sample_us;
        for (unsigned core = 0; core < 2; ++core) {
            uint64_t idle_delta = idle_us[core] - s_previous_idle_us[core];
            if (idle_delta > elapsed_us) idle_delta = elapsed_us;
            s_cpu_percent[core] = (int)((100 * (elapsed_us - idle_delta)) / elapsed_us);
        }
    }
    s_previous_cpu_sample_us = now_us;
    s_previous_idle_us[0] = idle_us[0];
    s_previous_idle_us[1] = idle_us[1];
#else
    (void)now_us;
#endif
}

static esp_err_t system_get(httpd_req_t *request)
{
    int64_t now_us = esp_timer_get_time();
    sample_cpu_usage(now_us);

    size_t internal_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    size_t psram_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    size_t internal_total = heap_caps_get_total_size(internal_caps);
    size_t internal_free = heap_caps_get_free_size(internal_caps);
    size_t psram_total = heap_caps_get_total_size(psram_caps);
    size_t psram_free = heap_caps_get_free_size(psram_caps);
    char cpu0[12] = "null";
    char cpu1[12] = "null";
    if (s_cpu_percent[0] >= 0) snprintf(cpu0, sizeof(cpu0), "%d", s_cpu_percent[0]);
    if (s_cpu_percent[1] >= 0) snprintf(cpu1, sizeof(cpu1), "%d", s_cpu_percent[1]);

    char json[512];
    int length = snprintf(json, sizeof(json),
        "{\"internal_heap_total_bytes\":%zu,\"internal_heap_free_bytes\":%zu,"
        "\"psram_heap_total_bytes\":%zu,\"psram_heap_free_bytes\":%zu,"
        "\"flash_total_bytes\":%lu,\"app_partition_bytes\":%lu,"
        "\"app_image_bytes\":%lu,\"cpu0_percent\":%s,\"cpu1_percent\":%s,"
        "\"cpu_configured_mhz\":%d,\"uptime_seconds\":%lld}",
        internal_total, internal_free, psram_total, psram_free,
        (unsigned long)s_flash_bytes, (unsigned long)s_app_partition_bytes,
        (unsigned long)s_app_image_bytes, cpu0, cpu1,
        CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, (long long)(now_us / 1000000));
    if (length < 0 || (size_t)length >= sizeof(json)) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Falha ao preparar informações do sistema");
        return ESP_FAIL;
    }
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, json, length);
}

static const httpd_uri_t s_system_get = {
    .uri = "/api/system",
    .method = HTTP_GET,
    .handler = system_get,
};

esp_err_t web_config_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    const size_t ssid_len = strlen(CONFIG_DRIVESTAR_AP_SSID);
    const size_t password_len = strlen(CONFIG_DRIVESTAR_AP_PASSWORD);
    if (ssid_len == 0 || ssid_len > 32 || password_len < 8 || password_len > 63) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t error = nvs_flash_init();
    if (error != ESP_OK) {
        return error;
    }
    load_flash_metrics();

    error = esp_netif_init();
    if (error != ESP_OK) {
        return error;
    }

    error = esp_event_loop_create_default();
    if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) {
        return error;
    }

    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_WIFI_AP();
    esp_netif_t *ap_netif = esp_netif_new(&netif_config);
    if (ap_netif == NULL) {
        return ESP_ERR_NO_MEM;
    }

    bool wifi_initialized = false;
    bool handler_registered = false;
    esp_event_handler_instance_t handler_instance = NULL;

    error = esp_netif_attach_wifi_ap(ap_netif);
    if (error != ESP_OK) {
        goto cleanup;
    }

    error = esp_wifi_set_default_wifi_ap_handlers();
    if (error != ESP_OK) {
        goto cleanup;
    }

    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    error = esp_wifi_init(&wifi_init);
    if (error != ESP_OK) {
        goto cleanup;
    }
    wifi_initialized = true;

    error = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                wifi_event_handler, NULL,
                                                &handler_instance);
    if (error != ESP_OK) {
        goto cleanup;
    }
    handler_registered = true;

    wifi_config_t wifi_config = {0};
    memcpy(wifi_config.ap.ssid, CONFIG_DRIVESTAR_AP_SSID, ssid_len);
    wifi_config.ap.ssid_len = ssid_len;
    memcpy(wifi_config.ap.password, CONFIG_DRIVESTAR_AP_PASSWORD, password_len);
    wifi_config.ap.channel = 1;
    wifi_config.ap.max_connection = 4;
    wifi_config.ap.authmode = WIFI_AUTH_WPA2_PSK;

    error = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (error != ESP_OK) {
        goto cleanup;
    }

    error = esp_wifi_set_mode(WIFI_MODE_AP);
    if (error != ESP_OK) {
        goto cleanup;
    }

    error = esp_wifi_set_config(WIFI_IF_AP, &wifi_config);
    if (error != ESP_OK) {
        goto cleanup;
    }

    error = esp_wifi_start();
    if (error != ESP_OK) {
        goto cleanup;
    }

    httpd_config_t http_config = HTTPD_DEFAULT_CONFIG();
    error = httpd_start(&s_http_server, &http_config);
    if (error != ESP_OK) {
        goto cleanup;
    }
    error = httpd_register_uri_handler(s_http_server, &s_settings_get);
    if (error != ESP_OK) {
        goto cleanup;
    }
    error = httpd_register_uri_handler(s_http_server, &s_settings_post);
    if (error != ESP_OK) {
        goto cleanup;
    }

    error = httpd_register_uri_handler(s_http_server, &s_telemetry_get);
    if (error != ESP_OK) {
        goto cleanup;
    }
    error = httpd_register_uri_handler(s_http_server, &s_system_get);
    if (error != ESP_OK) {
        goto cleanup;
    }

    s_started = true;
    ESP_LOGI(TAG, "Local AP and settings page started: SSID=%s",
             CONFIG_DRIVESTAR_AP_SSID);
    return ESP_OK;

cleanup:
    if (s_http_server) {
        httpd_stop(s_http_server);
        s_http_server = NULL;
    }
    if (wifi_initialized) {
        (void)esp_wifi_stop();
    }
    if (handler_registered) {
        (void)esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                    handler_instance);
    }
    (void)esp_wifi_clear_default_wifi_driver_and_handlers(ap_netif);
    esp_netif_destroy(ap_netif);
    if (wifi_initialized) {
        (void)esp_wifi_deinit();
    }
    return error;
}
