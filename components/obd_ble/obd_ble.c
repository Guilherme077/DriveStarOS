#include "obd_ble.h"

#include <ctype.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "obd_parser.h"
#include "telemetry_model.h"

#define GATT_TIMEOUT_MS 6000
#define RESPONSE_SIZE 256
#define NOTIFY_SIZE 96

typedef enum {
    EV_SYNC, EV_RESET, EV_FOUND, EV_SCAN_DONE, EV_CONNECTED, EV_DISCONNECTED,
    EV_SERVICE, EV_CHARACTERISTIC, EV_DESCRIPTOR, EV_GATT_DONE,
    EV_WRITE_DONE, EV_NOTIFICATION, EV_CONFIG_CHANGED
} event_kind_t;

typedef struct {
    event_kind_t kind;
    int status;
    uint16_t connection;
    uint16_t handle;
    uint16_t other_handle;
    uint8_t properties;
    ble_addr_t address;
    uint8_t length;
    char data[NOTIFY_SIZE];
} obd_event_t;

typedef struct {
    uint16_t connection;
    uint16_t service_start;
    uint16_t service_end;
    uint16_t notify_value;
    uint16_t descriptor_end;
    uint16_t write_value;
    uint16_t cccd;
    uint8_t write_properties;
} obd_link_t;

typedef struct {
    uint8_t pid;
    telemetry_signal_id_t signal;
    uint8_t bytes;
    int64_t interval_us;
    int64_t next_due_us;
    bool supported;
} pid_entry_t;

static const char *TAG = "obd_ble";
static QueueHandle_t s_events;
static atomic_bool s_scan_match;
static atomic_uint s_config_generation;
static bool s_address_filter;
static uint8_t s_target_address[6];

static bool uuid_matches(const ble_uuid_t *uuid, uint16_t short_id)
{
    if (uuid->type == BLE_UUID_TYPE_16) return ble_uuid_u16(uuid) == short_id;
    if (uuid->type != BLE_UUID_TYPE_128) return false;
    uint8_t expected[16] = {
        0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
        0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    expected[12] = short_id & 0xff;
    expected[13] = short_id >> 8;
    return memcmp(BLE_UUID128(uuid)->value, expected, sizeof(expected)) == 0;
}

static bool parse_address(const char *address, uint8_t bytes[6])
{
    if (!address || strlen(address) != 17) return false;
    for (unsigned i = 0; i < 6; ++i) {
        unsigned offset = i * 3;
        if (i < 5 && address[offset + 2] != ':') return false;
        int high = isxdigit((unsigned char)address[offset]) ?
            (isdigit((unsigned char)address[offset]) ? address[offset] - '0' :
             toupper((unsigned char)address[offset]) - 'A' + 10) : -1;
        int low = isxdigit((unsigned char)address[offset + 1]) ?
            (isdigit((unsigned char)address[offset + 1]) ? address[offset + 1] - '0' :
             toupper((unsigned char)address[offset + 1]) - 'A' + 10) : -1;
        if (high < 0 || low < 0) return false;
        bytes[5 - i] = (high << 4) | low;
    }
    return true;
}

esp_err_t obd_ble_get_address(char *buffer, size_t capacity)
{
    if (!buffer || capacity < 18) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t error = nvs_open("obd", NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        buffer[0] = '\0';
        return ESP_OK;
    }
    if (error != ESP_OK) return error;
    size_t length = capacity;
    error = nvs_get_str(handle, "mac", buffer, &length);
    nvs_close(handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        buffer[0] = '\0';
        return ESP_OK;
    }
    return error;
}

esp_err_t obd_ble_set_address(const char *address)
{
    if (!address) return ESP_ERR_INVALID_ARG;
    uint8_t bytes[6];
    if (*address && !parse_address(address, bytes)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t error = nvs_open("obd", NVS_READWRITE, &handle);
    if (error != ESP_OK) return error;
    error = *address ? nvs_set_str(handle, "mac", address) : nvs_erase_key(handle, "mac");
    if (error == ESP_ERR_NVS_NOT_FOUND && !*address) error = ESP_OK;
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    if (error == ESP_OK && s_events) {
        atomic_fetch_add(&s_config_generation, 1);
        obd_event_t event = {.kind = EV_CONFIG_CHANGED};
        if (xQueueSend(s_events, &event, pdMS_TO_TICKS(100)) != pdTRUE)
            ESP_LOGW(TAG, "Address saved; reconnect will apply it after restart");
    }
    return error;
}

static esp_err_t load_address(void)
{
    char address[18];
    esp_err_t error = obd_ble_get_address(address, sizeof(address));
    if (error != ESP_OK) return error;
    s_address_filter = *address != '\0';
    if (s_address_filter && !parse_address(address, s_target_address))
        return ESP_ERR_INVALID_ARG;
    return ESP_OK;
}

static void post(const obd_event_t *event)
{
    if (s_events) xQueueSend(s_events, event, 0);
}

static bool name_matches(const uint8_t *name, unsigned length)
{
    const char *wanted = CONFIG_DRIVESTAR_OBD_DEVICE_NAME;
    unsigned wanted_length = strlen(wanted);
    if (!wanted_length || length < wanted_length) return false;
    for (unsigned i = 0; i + wanted_length <= length; ++i) {
        unsigned j = 0;
        while (j < wanted_length &&
               toupper(name[i + j]) == toupper((unsigned char)wanted[j])) ++j;
        if (j == wanted_length) return true;
    }
    if (strcmp(wanted, "OBD") == 0) {
        const char fallback[] = "ELM";
        for (unsigned i = 0; i + 3 <= length; ++i)
            if (toupper(name[i]) == fallback[0] &&
                toupper(name[i + 1]) == fallback[1] &&
                toupper(name[i + 2]) == fallback[2]) return true;
    }
    return false;
}

static bool advertisement_matches(const struct ble_gap_disc_desc *disc)
{
    if (s_address_filter) return memcmp(disc->addr.val, s_target_address, 6) == 0;
    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data) != 0) return false;
    return fields.name && name_matches(fields.name, fields.name_len);
}

static int gap_callback(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    obd_event_t item = {0};
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        if (!atomic_load(&s_scan_match) && advertisement_matches(&event->disc)) {
            atomic_store(&s_scan_match, true);
            item.kind = EV_FOUND;
            item.address = event->disc.addr;
            ble_gap_disc_cancel();
            post(&item);
        }
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        item.kind = EV_SCAN_DONE;
        post(&item);
        break;
    case BLE_GAP_EVENT_CONNECT:
        item.kind = EV_CONNECTED;
        item.status = event->connect.status;
        item.connection = event->connect.conn_handle;
        post(&item);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        item.kind = EV_DISCONNECTED;
        item.status = event->disconnect.reason;
        item.connection = event->disconnect.conn.conn_handle;
        post(&item);
        break;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        item.kind = EV_NOTIFICATION;
        item.connection = event->notify_rx.conn_handle;
        item.handle = event->notify_rx.attr_handle;
        unsigned length = OS_MBUF_PKTLEN(event->notify_rx.om);
        if (length > sizeof(item.data)) length = sizeof(item.data);
        if (os_mbuf_copydata(event->notify_rx.om, 0, length, item.data) == 0) {
            item.length = length;
            post(&item);
        }
        break;
    }
    default:
        break;
    }
    return 0;
}

static int service_callback(uint16_t connection, const struct ble_gatt_error *error,
                            const struct ble_gatt_svc *service, void *arg)
{
    (void)arg;
    obd_event_t item = {.connection = connection, .status = error->status};
    if (!error->status && service && uuid_matches(&service->uuid.u, 0xfff0)) {
        item.kind = EV_SERVICE;
        item.handle = service->start_handle;
        item.other_handle = service->end_handle;
        post(&item);
    } else if (error->status) {
        item.kind = EV_GATT_DONE;
        post(&item);
    }
    return 0;
}

static int characteristic_callback(uint16_t connection, const struct ble_gatt_error *error,
                                   const struct ble_gatt_chr *chr, void *arg)
{
    (void)arg;
    obd_event_t item = {.connection = connection, .status = error->status};
    if (!error->status && chr) {
        item.kind = EV_CHARACTERISTIC;
        item.handle = chr->val_handle;
        item.other_handle = chr->def_handle;
        item.properties = chr->properties;
        item.status = uuid_matches(&chr->uuid.u, 0xfff1) ? 0xfff1 :
                      (uuid_matches(&chr->uuid.u, 0xfff2) ? 0xfff2 : 0);
    } else item.kind = EV_GATT_DONE;
    post(&item);
    return 0;
}

static int descriptor_callback(uint16_t connection, const struct ble_gatt_error *error,
                               uint16_t value_handle, const struct ble_gatt_dsc *dsc, void *arg)
{
    (void)value_handle;
    (void)arg;
    obd_event_t item = {.connection = connection, .status = error->status};
    if (!error->status && dsc) {
        item.kind = EV_DESCRIPTOR;
        item.handle = dsc->handle;
        item.status = ble_uuid_u16(&dsc->uuid.u);
    } else item.kind = EV_GATT_DONE;
    post(&item);
    return 0;
}

static int write_callback(uint16_t connection, const struct ble_gatt_error *error,
                          struct ble_gatt_attr *attr, void *arg)
{
    (void)attr;
    (void)arg;
    obd_event_t item = {.kind = EV_WRITE_DONE, .connection = connection,
                        .status = error->status};
    post(&item);
    return 0;
}

static void host_sync(void)
{
    obd_event_t event = {.kind = EV_SYNC};
    post(&event);
}

static void host_reset(int reason)
{
    obd_event_t event = {.kind = EV_RESET, .status = reason};
    post(&event);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static bool receive(obd_event_t *event, uint32_t timeout_ms)
{
    return xQueueReceive(s_events, event, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static bool wait_for(event_kind_t wanted, uint16_t connection, uint32_t timeout_ms,
                     obd_event_t *result)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < deadline) {
        int64_t remaining = (deadline - esp_timer_get_time()) / 1000;
        obd_event_t event;
        if (!receive(&event, remaining > 0 ? remaining : 1)) break;
        if (event.kind == EV_RESET || event.kind == EV_CONFIG_CHANGED ||
            (event.kind == EV_DISCONNECTED && event.connection == connection)) return false;
        if (event.kind == wanted && (!connection || event.connection == connection)) {
            if (result) *result = event;
            return true;
        }
    }
    return false;
}

static void publish(telemetry_signal_id_t signal, telemetry_status_t status, float value)
{
    telemetry_observation_t observation = {
        .signal = signal, .source = TEL_SOURCE_OBD, .status = status,
        .value = value, .monotonic_time_us = esp_timer_get_time(),
    };
    if (!telemetry_model_submit(&observation)) ESP_LOGW(TAG, "Observation queue full");
}

static void publish_unavailable(void)
{
    publish(TEL_SIGNAL_RPM, TEL_STATUS_MISSING, 0);
    publish(TEL_SIGNAL_OBD_SPEED, TEL_STATUS_MISSING, 0);
    publish(TEL_SIGNAL_COOLANT_TEMPERATURE, TEL_STATUS_MISSING, 0);
    publish(TEL_SIGNAL_AMBIENT_TEMPERATURE, TEL_STATUS_MISSING, 0);
}

static bool discover_gatt(obd_link_t *link)
{
    obd_event_t event;
    int rc = ble_gattc_disc_all_svcs(link->connection, service_callback, NULL);
    if (rc != 0) return false;
    int64_t deadline = esp_timer_get_time() + GATT_TIMEOUT_MS * 1000LL;
    bool done = false;
    while (esp_timer_get_time() < deadline) {
        if (!receive(&event, 250)) continue;
        if (event.kind == EV_DISCONNECTED || event.kind == EV_RESET ||
            event.kind == EV_CONFIG_CHANGED) return false;
        if (event.connection != link->connection) continue;
        if (event.kind == EV_SERVICE) {
            link->service_start = event.handle;
            link->service_end = event.other_handle;
        }
        if (event.kind == EV_GATT_DONE) {
            done = event.status == BLE_HS_EDONE;
            break;
        }
    }
    if (!done || !link->service_start) {
        ESP_LOGW(TAG, "GATT service FFF0 missing");
        return false;
    }

    rc = ble_gattc_disc_all_chrs(link->connection, link->service_start,
                                 link->service_end, characteristic_callback, NULL);
    if (rc != 0) return false;
    deadline = esp_timer_get_time() + GATT_TIMEOUT_MS * 1000LL;
    done = false;
    link->descriptor_end = link->service_end;
    uint16_t later_definition = 0;
    while (esp_timer_get_time() < deadline) {
        if (!receive(&event, 250)) continue;
        if (event.kind == EV_DISCONNECTED || event.kind == EV_RESET ||
            event.kind == EV_CONFIG_CHANGED) return false;
        if (event.connection != link->connection) continue;
        if (event.kind == EV_CHARACTERISTIC) {
            if (event.status == 0xfff1 && (event.properties & BLE_GATT_CHR_F_NOTIFY))
                link->notify_value = event.handle;
            if (event.status == 0xfff2 &&
                (event.properties & (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP))) {
                link->write_value = event.handle;
                link->write_properties = event.properties;
            }
            if (event.other_handle > link->notify_value && link->notify_value &&
                (!later_definition || event.other_handle < later_definition))
                later_definition = event.other_handle;
        }
        if (event.kind == EV_GATT_DONE) {
            done = event.status == BLE_HS_EDONE;
            break;
        }
    }
    if (!done || !link->notify_value || !link->write_value) {
        ESP_LOGW(TAG, "GATT FFF1 notification or FFF2 write missing");
        return false;
    }
    if (later_definition) link->descriptor_end = later_definition - 1;
    if (link->notify_value >= link->descriptor_end) return false;

    rc = ble_gattc_disc_all_dscs(link->connection, link->notify_value,
                                 link->descriptor_end, descriptor_callback, NULL);
    if (rc != 0) return false;
    deadline = esp_timer_get_time() + GATT_TIMEOUT_MS * 1000LL;
    done = false;
    while (esp_timer_get_time() < deadline) {
        if (!receive(&event, 250)) continue;
        if (event.kind == EV_DISCONNECTED || event.kind == EV_RESET ||
            event.kind == EV_CONFIG_CHANGED) return false;
        if (event.connection != link->connection) continue;
        if (event.kind == EV_DESCRIPTOR && event.status == BLE_GATT_DSC_CLT_CFG_UUID16)
            link->cccd = event.handle;
        if (event.kind == EV_GATT_DONE) {
            done = event.status == BLE_HS_EDONE;
            break;
        }
    }
    if (!done || !link->cccd) {
        ESP_LOGW(TAG, "GATT notification descriptor missing");
        return false;
    }
    uint8_t enable[2] = {1, 0};
    rc = ble_gattc_write_flat(link->connection, link->cccd, enable, sizeof(enable),
                              write_callback, NULL);
    if (rc != 0 || !wait_for(EV_WRITE_DONE, link->connection, GATT_TIMEOUT_MS, &event) ||
        event.status != 0) return false;
    ESP_LOGI(TAG, "GATT ready: notify=%u write=%u", link->notify_value, link->write_value);
    return true;
}

static bool elm_command(const obd_link_t *link, const char *command,
                        char response[RESPONSE_SIZE], uint32_t timeout_ms)
{
    char request[20];
    int length = snprintf(request, sizeof(request), "%s\r", command);
    if (length <= 0 || length >= sizeof(request)) return false;
    response[0] = '\0';
    bool needs_ack = (link->write_properties & BLE_GATT_CHR_F_WRITE) != 0;
    int rc = needs_ack
        ? ble_gattc_write_flat(link->connection, link->write_value, request,
                               length, write_callback, NULL)
        : ble_gattc_write_no_rsp_flat(link->connection, link->write_value, request, length);
    if (rc != 0) return false;

    bool acked = !needs_ack;
    bool prompted = false;
    size_t used = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < deadline) {
        int64_t remaining = (deadline - esp_timer_get_time()) / 1000;
        obd_event_t event;
        if (!receive(&event, remaining > 0 ? remaining : 1)) break;
        if (event.kind == EV_RESET || event.kind == EV_CONFIG_CHANGED ||
            (event.kind == EV_DISCONNECTED && event.connection == link->connection)) return false;
        if (event.connection != link->connection) continue;
        if (event.kind == EV_WRITE_DONE) {
            if (event.status != 0) return false;
            acked = true;
        }
        if (event.kind == EV_NOTIFICATION && event.handle == link->notify_value) {
            if (used + event.length >= RESPONSE_SIZE) return false;
            memcpy(response + used, event.data, event.length);
            used += event.length;
            response[used] = '\0';
            if (memchr(event.data, '>', event.length)) prompted = true;
        }
        if (acked && prompted) return true;
    }
    ESP_LOGW(TAG, "ELM timeout: %s", command);
    return false;
}

static bool elm_initialize(const obd_link_t *link)
{
    char response[RESPONSE_SIZE];
    const char *commands[] = {"ATZ", "ATE0", "ATS0", "ATL0", "ATH0",
                              "ATAT2", "ATSTFF", "ATAL"};
    for (unsigned i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        if (!elm_command(link, commands[i], response, i == 0 ? 6000 : 3000))
            return false;
        if (i != 0 && !strstr(response, "OK")) {
            ESP_LOGW(TAG, "ELM rejected %s: %s", commands[i], response);
            if (i <= 4) return false;
        }
    }
    char protocol[12];
    snprintf(protocol, sizeof(protocol), "ATSP%s", CONFIG_DRIVESTAR_OBD_PROTOCOL);
    if (!elm_command(link, protocol, response, 4000) || !strstr(response, "OK")) {
        ESP_LOGW(TAG, "ELM protocol setup failed: %s", protocol);
        return false;
    }
    ESP_LOGI(TAG, "ELM ready with %s", protocol);
    return true;
}

static bool probe_support(const obd_link_t *link, pid_entry_t *entries, unsigned count)
{
    char response[RESPONSE_SIZE];
    uint32_t maps[3] = {0};
    bool known[3] = {false};
    unsigned blocked_from = 3;
    for (unsigned block = 0; block < 3; ++block) {
        if (block && (!known[block - 1] ||
                      !obd_pid_supported(maps[block - 1], (block - 1) * 0x20,
                                         block * 0x20))) {
            blocked_from = block;
            break;
        }
        char command[5];
        snprintf(command, sizeof(command), "01%02X", block * 0x20);
        if (!elm_command(link, command, response, block == 0 ? 6000 : 3500))
            return false;
        uint8_t data[4];
        obd_reply_t reply = obd_parse_pid(response, block * 0x20, data, 4);
        if (reply != OBD_REPLY_DATA) {
            ESP_LOGW(TAG, "Vehicle support probe %s failed: %s", command, response);
            return false;
        }
        maps[block] = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                      ((uint32_t)data[2] << 8) | data[3];
        known[block] = true;
        ESP_LOGI(TAG, "PID support %s: %08lx", command, (unsigned long)maps[block]);
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned block = (entries[i].pid - 1) / 0x20;
        entries[i].supported = known[block] &&
            obd_pid_supported(maps[block], block * 0x20, entries[i].pid);
        publish(entries[i].signal, entries[i].supported ? TEL_STATUS_MISSING :
                (known[block] || block >= blocked_from ?
                 TEL_STATUS_UNSUPPORTED : TEL_STATUS_MISSING), 0);
    }
    return true;
}

static bool poll_signals(const obd_link_t *link, pid_entry_t *entries, unsigned count)
{
    unsigned failures = 0;
    char response[RESPONSE_SIZE];
    while (true) {
        int64_t now = esp_timer_get_time();
        pid_entry_t *next = NULL;
        for (unsigned i = 0; i < count; ++i)
            if (entries[i].supported &&
                (!next || entries[i].next_due_us < next->next_due_us))
                next = &entries[i];
        if (!next) return false;
        if (next->next_due_us > now) {
            obd_event_t event;
            uint32_t wait_ms = (uint32_t)((next->next_due_us - now) / 1000);
            if (receive(&event, wait_ms > 250 ? 250 : wait_ms + 1) &&
                (event.kind == EV_RESET || event.kind == EV_CONFIG_CHANGED ||
                 (event.kind == EV_DISCONNECTED && event.connection == link->connection)))
                return false;
            continue;
        }
        next->next_due_us = now + next->interval_us;
        char command[5];
        snprintf(command, sizeof(command), "01%02X", next->pid);
        if (!elm_command(link, command, response, 3500)) return false;
        uint8_t bytes[4];
        obd_reply_t reply = obd_parse_pid(response, next->pid, bytes, next->bytes);
        if (reply == OBD_REPLY_DATA) {
            telemetry_signal_id_t signal;
            float value;
            if (obd_decode_signal(next->pid, bytes, &signal, &value)) {
                publish(signal, TEL_STATUS_VALID, value);
                ESP_LOGI(TAG, "PID %02X: %.1f", next->pid, value);
            }
            failures = 0;
        } else {
            publish(next->signal, reply == OBD_REPLY_NO_DATA ? TEL_STATUS_MISSING :
                    TEL_STATUS_INVALID, 0);
            ESP_LOGW(TAG, "PID %02X reply %d: %s", next->pid, reply, response);
            if (++failures >= 3) return false;
        }
    }
}

static bool connect_adapter(obd_link_t *link)
{
    uint8_t own_address_type;
    if (ble_hs_id_infer_auto(0, &own_address_type) != 0) return false;
    atomic_store(&s_scan_match, false);
    struct ble_gap_disc_params params = {.passive = 0, .filter_duplicates = 0};
    int rc = ble_gap_disc(own_address_type, 10000, &params, gap_callback, NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "BLE scan failed: %d", rc);
        return false;
    }
    ESP_LOGI(TAG, "Scanning for ELM adapter");
    obd_event_t event;
    if (!wait_for(EV_FOUND, 0, 11000, &event)) return false;
    ble_addr_t address = event.address;
    rc = ble_gap_connect(own_address_type, &address, 10000, NULL, gap_callback, NULL);
    if (rc != 0 || !wait_for(EV_CONNECTED, 0, 11000, &event) || event.status != 0) {
        ESP_LOGW(TAG, "BLE connection failed: %d", rc);
        return false;
    }
    link->connection = event.connection;
    ESP_LOGI(TAG, "BLE connected to ELM adapter");
    return true;
}

static void obd_task(void *arg)
{
    (void)arg;
    obd_event_t event;
    if (!wait_for(EV_SYNC, 0, 10000, &event)) {
        ESP_LOGE(TAG, "BLE host did not synchronize");
        vTaskDelete(NULL);
        return;
    }
    uint32_t backoff_ms = 1000;
    while (true) {
        obd_link_t link = {0};
        if (load_address() != ESP_OK) ESP_LOGW(TAG, "Saved BLE address invalid");
        unsigned generation = atomic_load(&s_config_generation);
        if (connect_adapter(&link)) {
            if (discover_gatt(&link)) {
                for (unsigned attempt = 0; attempt < 2; ++attempt) {
                    if (atomic_load(&s_config_generation) != generation) break;
                    if (!elm_initialize(&link)) break;
                    pid_entry_t pids[] = {
                        {.pid = 0x0c, .signal = TEL_SIGNAL_RPM, .bytes = 2,
                         .interval_us = 700000},
                        {.pid = 0x0d, .signal = TEL_SIGNAL_OBD_SPEED, .bytes = 1,
                         .interval_us = 700000},
                        {.pid = 0x05, .signal = TEL_SIGNAL_COOLANT_TEMPERATURE, .bytes = 1,
                         .interval_us = 5000000},
                        {.pid = 0x46, .signal = TEL_SIGNAL_AMBIENT_TEMPERATURE, .bytes = 1,
                         .interval_us = 5000000},
                    };
                    unsigned count = sizeof(pids) / sizeof(pids[0]);
                    if (probe_support(&link, pids, count)) {
                        ESP_LOGI(TAG, "Vehicle OBD polling started");
                        backoff_ms = 1000;
                        poll_signals(&link, pids, count);
                    }
                    if (atomic_load(&s_config_generation) != generation) break;
                    ESP_LOGW(TAG, "Recovering ELM session");
                }
            }
            ble_gap_terminate(link.connection, BLE_ERR_REM_USER_CONN_TERM);
        }
        ble_gap_disc_cancel();
        publish_unavailable();
        uint32_t delay_ms = backoff_ms + esp_random() % 250;
        ESP_LOGW(TAG, "OBD unavailable; retry in %lu ms", (unsigned long)delay_ms);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
        if (backoff_ms < 16000) backoff_ms *= 2;
    }
}

esp_err_t obd_ble_start(void)
{
    const char *protocol = CONFIG_DRIVESTAR_OBD_PROTOCOL;
    if (strlen(protocol) != 1 || !isxdigit((unsigned char)protocol[0]))
        return ESP_ERR_INVALID_ARG;
    esp_err_t error = nvs_flash_init();
    if (error != ESP_OK) return error;
    error = load_address();
    if (error != ESP_OK) return error;
    s_events = xQueueCreate(24, sizeof(obd_event_t));
    if (!s_events) return ESP_ERR_NO_MEM;
    error = nimble_port_init();
    if (error != ESP_OK) {
        vQueueDelete(s_events);
        s_events = NULL;
        return error;
    }
    ble_hs_cfg.sync_cb = host_sync;
    ble_hs_cfg.reset_cb = host_reset;
    nimble_port_freertos_init(host_task);
    if (xTaskCreate(obd_task, "obd_ble", 6144, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "OBD task creation failed");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
