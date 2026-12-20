#pragma once

inline bool touch_latch_update(bool &was_active, bool active) {
    const bool rising_edge = active && !was_active;
    was_active = active;
    return rising_edge;
}

inline void touch_latch_sync(bool &was_active, bool physical_active) {
    was_active = physical_active;
}
