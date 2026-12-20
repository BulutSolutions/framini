#pragma once

#include <cstdint>

struct TouchPoint {
    bool active;
    int16_t x;  // upright (UI) coordinates: what the screens are hit-tested with
    int16_t y;
    uint32_t timestamp_ms;
    int16_t raw_x;  // panel coordinates: what an LVGL input device takes (LVGL rotates it for a turned UI)
    int16_t raw_y;
};

bool touch_driver_init();
// Wait until the controller ACKs on I2C and the sampler task is running.
// Readiness does not require a touch sample or active user contact.
bool touch_driver_wait_ready(uint32_t timeout_ms);
bool touch_driver_get_sample(TouchPoint &sample);
bool touch_driver_get_current_sample(TouchPoint &sample);
void touch_driver_flush();
