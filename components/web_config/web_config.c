#include "web_config.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "nvs_flash.h"
#include "obd_ble.h"
#include "sdkconfig.h"
#include "telemetry_model.h"

static const char *TAG = "web_config";
static bool s_started;
static httpd_handle_t s_http_server;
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
