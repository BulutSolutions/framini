#pragma once

#include "playlist.h"
#include "transition.h"

#include <cstdint>

constexpr uint8_t IMAGE_DURATION_DEFAULT_SECONDS = 5;
constexpr uint8_t IMAGE_DURATION_MIN_SECONDS = 1;
// One minute is long enough for deliberate display without making an
// accidental setting feel like the player has stopped responding.
constexpr uint8_t IMAGE_DURATION_MAX_SECONDS = 60;

struct AppPreferences {
    PlayMode play_mode;
    bool sort_descending;
    uint8_t brightness_percent;
    uint32_t accent_rgb;
    uint32_t text_rgb;
    uint32_t dim_rgb;
    uint8_t image_duration_seconds;
    TransitionEffect transition_effect;
    uint16_t sleep_timeout_minutes;
    bool night_mode_enabled;
    uint8_t night_start_hour;
    uint8_t night_end_hour;
    uint8_t night_brightness;
    // Former browser offset (minutes east, 0 = never set): read only for the one-time hande_time migration.
    int16_t timezone_offset_minutes;
    bool match_icons;
};

AppPreferences app_preferences_load();
AppPreferences app_preferences_defaults();
AppPreferences app_preferences_sanitize(const AppPreferences &preferences);
void app_preferences_save(const AppPreferences &preferences);
bool app_preferences_reset();
