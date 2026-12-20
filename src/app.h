#pragma once

#include "playlist.h"
#include "sd_card.h"
#include "transition.h"

#include <cstddef>
#include <cstdint>

enum class AppSettingId : uint8_t {
    BRIGHTNESS,
    THEME_SIGNATURE,
    THEME_TEXT,
    THEME_DIM,
    PLAY_MODE,
    SORT_DESCENDING,
    IMAGE_DURATION,
    TRANSITION_EFFECT,
    SLEEP_TIMEOUT,
    NIGHT_MODE_CONFIG,
    RESET_PREFERENCES,
    CATALOG_REFRESH,
    VIDEO_UPLOAD_STATE,
};

struct AppSettingsCommand {
    AppSettingId id;
    uint32_t value;
    bool persist;
};

struct AppSettingsSnapshot {
    uint8_t brightness;
    uint32_t accent;
    uint32_t text;
    uint32_t dim;
    PlayMode play_mode;
    bool sort_descending;
    uint8_t image_duration_seconds;
    TransitionEffect transition_effect;
    uint16_t sleep_timeout_minutes;
    bool night_mode_enabled;
    uint8_t night_start_hour;
    uint8_t night_end_hour;
    uint8_t night_brightness;
    std::size_t video_count;
    SdStatus sd_status;
};

constexpr std::size_t APP_UPLOAD_FILENAME_CAPACITY = 129;

struct AppUploadSnapshot {
    bool active;
    bool complete;
    uint32_t generation;
    uint64_t received_bytes;
    uint64_t total_bytes;
    char filename[APP_UPLOAD_FILENAME_CAPACITY];
};

inline uint32_t encode_night_mode_config(bool enabled, uint8_t start_h, uint8_t end_h, uint8_t bri) {
    uint32_t v = 0;
    if (enabled) v |= 1U;
    v |= (static_cast<uint32_t>(start_h & 0x1F) << 1);
    v |= (static_cast<uint32_t>(end_h & 0x1F) << 6);
    v |= (static_cast<uint32_t>(bri & 0x7F) << 11);
    return v;
}

inline void decode_night_mode_config(uint32_t v, bool &enabled, uint8_t &start_h, uint8_t &end_h, uint8_t &bri) {
    enabled = (v & 1U) != 0;
    start_h = static_cast<uint8_t>((v >> 1) & 0x1F);
    end_h = static_cast<uint8_t>((v >> 6) & 0x1F);
    bri = static_cast<uint8_t>((v >> 11) & 0x7F);
}

void app_setup();
void app_loop();
// A web page's browser clock (UTC seconds, 0 = absent) and IANA zone (nullptr = absent) -> hande_time.
void app_system_time_sync(uint32_t epoch, const char *zone);

#include "playback_overlay.h"

// Safe cross-task settings bridge used by the local HTTP owner task.
bool app_settings_enqueue(const AppSettingsCommand &command);
void app_settings_get_snapshot(AppSettingsSnapshot &snapshot);
void app_drain_settings_commands();
// UI owner only, at a safe playback frame boundary (also the paused-playback
// controls). Runs the System Menu; if it is open, holds playback here
// until it closes, then returns true so the caller repaints its frame.
bool app_poll_system_menu();
// The System Menu's Factory Reset: Framini settings only. Photos,
// videos, other apps and saved networks stay.
bool framini_factory_reset();
// Published by the WiFi owner task and consumed by the Arduino loop task.
// notify_state_change is for lifecycle edges only; progress updates should
// publish the snapshot without enqueueing one command per chunk.
bool app_upload_publish_snapshot(const AppUploadSnapshot &snapshot,
                                 bool notify_state_change);
void app_upload_get_snapshot(AppUploadSnapshot &snapshot);

// Remote playback control & trigger bridge
bool app_playback_trigger(const char *filename);
bool app_playback_control(PlaybackCommand command);
// Video upload vs playback (both called from the WiFi owner task). While an
// upload session is open, playback cannot start or advance. hold returns true
// when playback was running and has been asked to stop; the caller then waits
// for the SD mutex. After release, an interrupted item is replayed from its
// start once the UI is back on the library screen.
bool app_upload_hold_playback();
void app_upload_release_playback();
void app_get_playback_status(char *out_filename, std::size_t capacity,
                             int &out_position, int &out_total, bool &out_playing);
