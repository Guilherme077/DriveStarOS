#include "app_core.h"
#include "telemetry_model.h"
#include<stdio.h>
#include<stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

typedef enum {
    APP_EVENT_BOOT,
} app_event_t;

typedef enum {
    APP_STATE_IDLE,
} app_state_t;

static QueueHandle_t s_event_queue = NULL;

static void heartbeat_task(void *argument){
    (void)argument;

    while(true) {
        printf("System running\n");
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void supervisor_task(void *argument){
    app_state_t state = APP_STATE_IDLE;
    app_event_t event;

    while (true)
    {
        if(xQueueReceive(s_event_queue, &event, portMAX_DELAY) == pdTRUE){
            if(event == APP_EVENT_BOOT){
                printf("Supervisor state: idle\n");
            }
        }
    }
    
}

void app_core_start(void){
    s_event_queue = xQueueCreate(8, sizeof(app_event_t));
    if(s_event_queue == NULL){
        printf("Failed to create Event Queue\n");
        return;
    }
    app_event_t event = APP_EVENT_BOOT;
    xQueueSend(s_event_queue, &event, 0);

    BaseType_t result = xTaskCreate(
        supervisor_task,       // Function the task runs
        "supervisor",          // Name shown in diagnostics
        4096,                 // Stack size in bytes in ESP-IDF
        NULL,                 // Argument passed to the function
        tskIDLE_PRIORITY + 1, // Priority
        NULL                  // Task handle; unused here
    );

    if (result != pdPASS) {
        printf("Failed to create the supervisor task\n");
    }

    result = xTaskCreate(
        heartbeat_task,       // Function the task runs
        "heartbeat",          // Name shown in diagnostics
        4096,                 // Stack size in bytes in ESP-IDF
        NULL,                 // Argument passed to the function
        tskIDLE_PRIORITY + 1, // Priority
        NULL                  // Task handle; unused here
    );

    if (result != pdPASS) {
        printf("Failed to create heartbeat task\n");
    }

    if(telemetry_model_start() == false){
        printf("Failed to create telemetry model task\n");
    }
}