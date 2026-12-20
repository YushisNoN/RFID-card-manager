#include <stdio.h>
#include "web-client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "CV-agregator.h"

#include "esp_timer.h"
#include "esp_log.h"

static void timer_callback(void *arg)
{
    BaseType_t xReture = xSemaphoreTake(xMutex, 1000);
    int amount = 0;
    if(xReture == pdTRUE) {
        amount = get_results();
        refresh();
        xSemaphoreGive(xMutex);
    }
    send_state_log(amount);
}
static void cv_task(void *arg)
{
    init();
    process();
    vTaskDelete(NULL);
}
static void state_sender_task(void *arg)
{
    web_client_init(); 
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(12000));

        int amount = 0;
        if (xSemaphoreTake(xMutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
            amount = get_results();
            refresh();
            xSemaphoreGive(xMutex);
        }
        send_state_log(amount);
    }
}

void app_main(void)
{

    xTaskCreate(state_sender_task, "state_sender", 8192, NULL, 5, NULL);
    xTaskCreatePinnedToCore(cv_task, "cv_task", 16384, NULL, 5, NULL, 1);

}
