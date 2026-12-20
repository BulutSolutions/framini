#include "touch_driver.h"
#include "config.h"
#include "hande_touch.h"

// Framini's touch over the shared touch pipeline (src/hande_touch.cpp). LVGL is render-only here
//: no LVGL input device, every touch is hit-tested by app.cpp from the raw sample queue and the
// current sample. Core runs the sampler task with Framini's settings; this file only converts samples.
//
// Kept from the old driver: 25 ms sampler on core 0 (priority 2, 3 KB stack), 16-deep drop-oldest queue that also
// carries idle (inactive) samples, 400 kHz bus, 20 ms lock per read, 2 ms between register write and report read,
// release on the first no-contact read, and a failed read publishes nothing and keeps the previous sample.

namespace {

TouchPoint to_touch_point(const HandeTouchSample& s) {
    return TouchPoint{s.pressed, s.visual[0].x, s.visual[0].y, s.ms, s.raw[0].x, s.raw[0].y};
}

HandeTouchConfig make_config() {
    HandeTouchConfig c;
    c.reset_pin = true;
    c.begin_wire = true;
    c.i2c_clock_hz = 400000;
    c.wire_timeout_ms = 0;
    c.lock_timeout_ms = 20;
    c.report_delay_us = 2000;  // the old driver's delay(2)
    c.filter.release_after_no_contact = 1;
    c.filter.hold_on_bus_busy = 255;  // core does not queue busy holds: same as "publish nothing"
    c.sampler_period_ms = TOUCH_SAMPLE_INTERVAL_MS;
    c.sampler_wake_on_int = false;
    c.sampler_core = TOUCH_SAMPLER_TASK_CORE;
    c.sampler_priority = TOUCH_SAMPLER_TASK_PRIORITY;
    c.sampler_stack = TOUCH_SAMPLER_TASK_STACK;
    c.lvgl_indev = false;
    c.sample_queue = true;  // core depth 16 = TOUCH_SAMPLE_QUEUE_LENGTH
    return c;
}

}  // namespace

static_assert(TOUCH_SAMPLE_QUEUE_LENGTH == 16, "core hande_touch sample queue depth is 16");

bool touch_driver_init() {
    // Core reports false when the controller does not answer at init; the old driver only failed on resource
    // errors and left the controller check to touch_driver_wait_ready(). Keep that split: the startup gate decides.
    hande_touch_init(make_config());
    return true;
}

bool touch_driver_wait_ready(uint32_t timeout_ms) { return hande_touch_wait_ready(timeout_ms); }

bool touch_driver_get_sample(TouchPoint& sample) {
    HandeTouchSample s;
    if (!hande_touch_pop_sample(&s)) return false;
    sample = to_touch_point(s);
    return true;
}

bool touch_driver_get_current_sample(TouchPoint& sample) {
    // Valid once the sampler has completed a read (the old driver: after its first successful read).
    if (hande_touch_stats().reads == 0) return false;
    sample = to_touch_point(hande_touch_current());
    return true;
}

void touch_driver_flush() { hande_touch_flush(); }
