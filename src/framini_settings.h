#pragma once

#include <cstdint>

// Framini's rows on the shared Settings screen.
// The rows live in framini_settings.cpp; the storage and the apply path stay in app.cpp (AppPreferences, NVS
// "fm_player"), the same functions the web Settings page reaches through the settings command queue.

// The display settings the device screen edits, with the web Settings page's ranges: brightness 0..100 %,
// night hours 0..23, night brightness 0..50 %, screen off after 0 (never) / 1 / 5 / 15 / 30 / 60 min.
struct FraminiDisplaySettings {
    uint8_t brightness_percent;
    bool night_enabled;
    uint8_t night_start_hour;
    uint8_t night_end_hour;
    uint8_t night_brightness;
    uint16_t sleep_timeout_minutes;
};

// Implemented by app.cpp. apply() changes the panel at once (live, while a slider is dragged); app.cpp saves the
// preferences shortly after the last change and when Settings closes.
FraminiDisplaySettings app_display_settings();
void app_display_settings_apply(const FraminiDisplaySettings &settings);
// "Reset Framini settings" (Settings > Videos > RESET): the shared "Reset Framini?" confirmation
// (hande_system_menu_open_reset()).
void app_reset_ui_preferences();

// Opens the shared Settings screen with Framini's rows and accent.
void framini_settings_open();

bool app_matching_icons();
void app_save_theme(uint32_t rgb, bool match_icons);
