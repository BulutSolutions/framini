#include "sd_mutex.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

static SemaphoreHandle_t g_sd_mutex = NULL;

bool sd_mutex_init(void) {
    if (g_sd_mutex) return true;
    g_sd_mutex = xSemaphoreCreateMutex();
    if (!g_sd_mutex) {
        Serial.println("[SD] ERROR: Failed to create SD mutex");
        return false;
    }
    Serial.println("[SD] Shared SD mutex initialized");
    return true;
}

bool sd_mutex_lock(uint32_t timeout_ms) {
    if (!g_sd_mutex) return false;
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (ticks == 0) ticks = 1;
    return xSemaphoreTake(g_sd_mutex, ticks) == pdTRUE;
}

void sd_mutex_unlock(void) {
    if (!g_sd_mutex) return;
    xSemaphoreGive(g_sd_mutex);
}
