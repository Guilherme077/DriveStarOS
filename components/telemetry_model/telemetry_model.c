#include "telemetry_model.h"
#include<stdio.h>
#include<stdbool.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"

static QueueHandle_t s_snapshot_queue = NULL;
static QueueHandle_t s_observation_queue = NULL;

static const int64_t s_freshness_limit_us[TEL_SIGNAL_COUNT] = {
    [TEL_SIGNAL_RPM] = 3000000LL,
    [TEL_SIGNAL_AMBIENT_TEMPERATURE] = 15000000LL,
    [TEL_SIGNAL_COOLANT_TEMPERATURE] = 15000000LL,
    [TEL_SIGNAL_OBD_SPEED] = 3000000LL,
    [TEL_SIGNAL_GPS_SPEED] = 3000000LL,
};

bool telemetry_observation_has_value(const telemetry_observation_t *observation){
    if(observation == NULL){
        return false;
    }
    if((*observation).status != TEL_STATUS_VALID){
        return false;
    }
    if(!isfinite((*observation).value)){
        return false;
    }
    return true;
}

telemetry_snapshot_t telemetry_snapshot_init(void){
    telemetry_snapshot_t snapshot = {0};

    for (int i = 0; i < TEL_SIGNAL_COUNT; ++i) {
        telemetry_observation_t *observation = &snapshot.observations[i];

        observation->signal = (telemetry_signal_id_t)i;
        observation->source = (i == TEL_SIGNAL_GPS_SPEED)
            ? TEL_SOURCE_GPS
            : TEL_SOURCE_OBD;
        observation->status = TEL_STATUS_MISSING;
    }

    return snapshot;
}

bool telemetry_snapshot_apply_observation(telemetry_snapshot_t *snapshot, const telemetry_observation_t *observation){
    if(snapshot == NULL) return false;
    if(observation == NULL) return false;
    if(observation->signal < 0 || observation->signal > TEL_SIGNAL_COUNT-1) return false;
    if(observation->status == TEL_STATUS_VALID && !isfinite(observation->value)) return false;
    if(observation->monotonic_time_us < 0) return false;

    const telemetry_observation_t *current = &snapshot->observations[observation->signal];
    if(observation->monotonic_time_us < current->monotonic_time_us) return false;

    snapshot->observations[observation->signal] = *observation;
    return true;
}

static void aggregator_task(void *argument){
    (void)argument;

    telemetry_snapshot_t snapshot = telemetry_snapshot_init();
    telemetry_observation_t observation;

    while(true){
        bool changed = false;

        if (xQueueReceive(s_observation_queue, &observation, pdMS_TO_TICKS(250)) == pdTRUE) {
            changed = telemetry_snapshot_apply_observation(&snapshot, &observation);
        }

        int64_t now_us = esp_timer_get_time();
        for (int signal = 0; signal < TEL_SIGNAL_COUNT; ++signal) {
            if (telemetry_snapshot_mark_stale(&snapshot, (telemetry_signal_id_t)signal, now_us, s_freshness_limit_us[signal])) {
                changed = true;
            }
        }

        if (changed) {
            ++snapshot.sequence_number;
            snapshot.monotonic_time_us = now_us;
            xQueueOverwrite(s_snapshot_queue, &snapshot);
        }
    }
}

bool telemetry_model_start(void){
    s_observation_queue = xQueueCreate(16, sizeof(telemetry_observation_t));
    if (s_observation_queue == NULL) return false;

    s_snapshot_queue = xQueueCreate(1, sizeof(telemetry_snapshot_t));
    if (s_snapshot_queue == NULL) {
        vQueueDelete(s_observation_queue);
        s_observation_queue = NULL;
        return false;
    }

    telemetry_snapshot_t initial = telemetry_snapshot_init();
    xQueueOverwrite(s_snapshot_queue, &initial);

    BaseType_t result = xTaskCreate(
        aggregator_task,
        "aggregator",
        4096,
        NULL,
        tskIDLE_PRIORITY + 1,
        NULL
    );

    if(result != pdPASS){
        vQueueDelete(s_observation_queue);
        s_observation_queue = NULL;
        vQueueDelete(s_snapshot_queue);
        s_snapshot_queue = NULL;
        return false;
    }

    return true;
}

bool telemetry_model_submit(const telemetry_observation_t *observation){

    if(observation == NULL) return false;
    if(s_observation_queue == NULL) return false;

    if(xQueueSend(s_observation_queue, observation, 0) == pdTRUE) return true;
    return false;
}

bool telemetry_model_get_snapshot(telemetry_snapshot_t *out)
{
    if (out == NULL || s_snapshot_queue == NULL) {
        return false;
    }

    return xQueuePeek(s_snapshot_queue, out, 0) == pdTRUE;
}

bool telemetry_snapshot_mark_stale(telemetry_snapshot_t *snapshot, telemetry_signal_id_t signal, int64_t now_us, int64_t max_age_us){
    if (snapshot == NULL || (unsigned int)signal >= TEL_SIGNAL_COUNT || max_age_us <= 0) {
        return false;
    }

    telemetry_observation_t *observation = &snapshot->observations[signal];
    if (observation->status != TEL_STATUS_VALID ||
        observation->monotonic_time_us < 0 ||
        now_us < observation->monotonic_time_us) {
        return false;
    }

    if (now_us - observation->monotonic_time_us <= max_age_us) {
        return false;
    }

    observation->status = TEL_STATUS_STALE;
    return true;
}
