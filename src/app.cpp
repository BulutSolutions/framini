#include "app.h"
#include "app_preferences.h"
#include "battery_manager.h"
#include "browser_ui.h"
#include "cinema_preview.h"
#include "config.h"
#include "display_driver.h"
#include "file_catalog.h"
#include "framini_settings.h"
#include "hande_orientation.h"
#include "hande_settings.h"
#include "hande_splash.h"
#include "hande_time.h"
#include "hande_touch.h"
#include "i2c_mutex.h"
#include "menu_ui.h"
#include "playback_overlay.h"
#include "playlist.h"
#include "version.h"
#include "sd_card.h"
#include "sd_mutex.h"
#include "splash_emblem.h"
#include "hande_system_menu.h"
#include "touch_driver.h"
#include "touch_latch.h"
#include "upload_playback_gate.h"
#include "ui_theme.h"
#include "video_player.h"
#include "wifi_manager.h"

#include <Arduino.h>
#include <Preferences.h>
#include <SD.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <string>

namespace {
enum class AppState {
    BOOT,
    MOUNT_ERROR,
    BROWSER,
    SETTINGS,  // the shared Settings screen is open (opened from BROWSER or MOUNT_ERROR)
    RECEIVING_UPLOAD,
    PLAYING,
    PLAYBACK_ERROR,
};

AppState s_state = AppState::BOOT;
FileCatalog s_catalog;
BrowserUi s_browser;
VideoPlayer s_player;
Playlist s_playlist;
PlayMode s_play_mode = PlayMode::SEQUENTIAL;
AppPreferences s_preferences = app_preferences_defaults();
bool s_touch_was_active = false;
bool s_catalog_readable = true;
bool s_browser_touch_tracking = false;
bool s_browser_touch_started_in_list = false;
bool s_browser_tap_candidate_valid = false;
TouchPoint s_browser_tap_candidate{};
int16_t s_browser_touch_start_x = 0;
int16_t s_browser_touch_start_y = 0;
int16_t s_browser_drag_x = 0;
int32_t s_browser_touch_max_movement = 0;
bool s_playback_overlay_pending = false;
bool s_overlay_browse_mode = false;
// Own the name independently of the current_path string in the player loop.
char s_playback_filename[APP_UPLOAD_FILENAME_CAPACITY] = {};
int s_playback_position = 0;
int s_playback_total = 0;
AppState s_settings_return_state = AppState::BROWSER;
bool s_settings_wait_release = false;  // ignore a finger that was already down when Settings opened
bool s_settings_fed_pressed = false;
int16_t s_settings_fed_x = 0;
int16_t s_settings_fed_y = 0;
bool s_settings_dirty = false;  // display settings changed on the device, not saved yet
uint32_t s_settings_changed_ms = 0;
uint32_t s_settings_refreshed_ms = 0;
uint32_t s_sd_presence_probed_ms = 0;
uint8_t s_sd_presence_probe_failures = 0;
QueueHandle_t s_settings_queue = nullptr;
portMUX_TYPE s_settings_snapshot_mux = portMUX_INITIALIZER_UNLOCKED;
AppSettingsSnapshot s_settings_snapshot{
    80,
    UI_THEME_DEFAULT_ACCENT,
    UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].text,
    UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].text_dim,
    PlayMode::SEQUENTIAL,
    false,
    IMAGE_DURATION_DEFAULT_SECONDS,
    TRANSITION_EFFECT_DEFAULT,
    0,
    false,
    22,
    7,
    10,
    0,
    SdStatus::UNINITIALIZED,
};
AppUploadSnapshot s_upload_snapshot{};
AppUploadSnapshot s_rendered_upload_snapshot{};
uint32_t s_dismissed_upload_generation = 0;
uint32_t s_catalog_refreshed_upload_generation = 0;
bool s_upload_screen_rendered = false;
uint32_t s_last_activity_ms = 0;
bool s_display_sleeping = false;
static bool s_night_mode_active = false;
static uint32_t s_last_night_check_ms = 0;

void drain_settings_commands();
void orientation_service_playback(const uint16_t *frame, int16_t x, int16_t y, int16_t w, int16_t h);
void rescan(bool show_browser = true, bool reset_scroll = true);
void refresh_upload_screen();
void wake_for_system_menu();
bool system_menu_service();


static std::atomic<PlaybackCommand> s_remote_playback_command{PlaybackCommand::NONE};
static char s_remote_trigger_filename[VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 1] = {};
static std::atomic<bool> s_remote_trigger_pending{false};
// Guards s_upload_gate; shared by the WiFi owner task and the loop task.
static portMUX_TYPE s_upload_gate_mux = portMUX_INITIALIZER_UNLOCKED;
static UploadPlaybackGate s_upload_gate;

static const char *path_basename(const char *path) {
    const char *slash = std::strrchr(path, '/');
    return slash != nullptr ? slash + 1 : path;
}

void reset_overlay_browse_mode() {
    s_overlay_browse_mode = false;
}

const char *playback_error_message(PlaybackResult result) {
    switch (result) {
        case PlaybackResult::OPEN_FAILED: return "The file could not be opened";
        case PlaybackResult::DECODE_FAILED: return "The media data is invalid";
        case PlaybackResult::FRAME_TOO_LARGE:
        case PlaybackResult::UNSUPPORTED_FRAME:
            return "A frame is larger than the display";
        case PlaybackResult::OUT_OF_MEMORY:
            return "There is not enough memory to decode this media";
        case PlaybackResult::IO_ERROR: return "The SD card could not be read";
        default: return "The media could not be played";
    }
}

PlaybackCommand playback_control_requested(
    bool allow_overlay, const uint16_t *frame,
    int16_t video_x, int16_t video_y, int16_t video_w, int16_t video_h) {
    drain_settings_commands();
    orientation_service_playback(frame, video_x, video_y, video_w, video_h);
    // Never enter a modal UI while the decoder holds the SD mutex. Safe frame
    // boundaries supply the retained frame to restore after cancel/timeout.
    if (allow_overlay && app_poll_system_menu()) {
        display_driver_clear(UI_COLOR_BLACK);
        if (frame != nullptr && video_w > 0 && video_h > 0) {
            display_driver_push_be_rgb565(frame, video_x, video_y, video_w, video_h);
        }
    }
    const PlaybackCommand remote = s_remote_playback_command.exchange(PlaybackCommand::NONE);
    if (remote != PlaybackCommand::NONE) {
        return remote;
    }
    TouchPoint point;
    while (touch_driver_get_sample(point)) {
        if (touch_latch_update(s_touch_was_active, point.active)) {
            s_playback_overlay_pending = true;
        }
    }
    if (!allow_overlay ||
        (!s_playback_overlay_pending && !s_overlay_browse_mode)) {
        return PlaybackCommand::NONE;
    }

    s_playback_overlay_pending = false;
    const PlaybackCommand command = playback_overlay_run(
        frame, video_x, video_y, video_w, video_h, s_playback_filename,
        s_playback_position, s_playback_total, s_overlay_browse_mode,
        s_catalog.activePlaylistName().c_str());
    if (command == PlaybackCommand::NEXT ||
        command == PlaybackCommand::PREV) {
        s_overlay_browse_mode = true;
    } else if (command == PlaybackCommand::NONE ||
               command == PlaybackCommand::STOP) {
        s_overlay_browse_mode = false;
    }
    TouchPoint current;
    if (touch_driver_get_current_sample(current)) {
        touch_latch_sync(s_touch_was_active, current.active);
    }
    return command;
}

bool next_tap(TouchPoint &tap) {
    TouchPoint point;
    bool found = false;
    while (touch_driver_get_sample(point)) {
        if (touch_latch_update(s_touch_was_active, point.active)) {
            tap = point;
            found = true;
        }
    }
    return found;
}

void collect_browser_tap_candidate() {
    TouchPoint candidate;
    if (next_tap(candidate) && !s_browser_tap_candidate_valid) {
        s_browser_tap_candidate = candidate;
        s_browser_tap_candidate_valid = true;
    }
}

bool next_browser_tap(TouchPoint &tap, int &swipe) {
    TouchPoint current;
    if (!touch_driver_get_current_sample(current)) {
        return next_tap(tap);
    }

    if (!s_browser_touch_tracking) {
        if (!current.active) return next_tap(tap);

        s_browser_touch_tracking = true;
        s_browser_touch_started_in_list =
            current.y >= UI_LIST_TOP && current.y < UI_LIST_BOTTOM;
        s_browser_touch_start_x = current.x;
        s_browser_touch_start_y = current.y;
        s_browser_drag_x = 0;
        s_browser_touch_max_movement = 0;
        s_browser_tap_candidate_valid = false;
        collect_browser_tap_candidate();
        return false;
    }

    collect_browser_tap_candidate();
    if (current.active) {
        const int32_t movement_x =
            abs(static_cast<int32_t>(current.x) -
                s_browser_touch_start_x);
        const int32_t movement_y =
            abs(static_cast<int32_t>(current.y) -
                s_browser_touch_start_y);
        s_browser_touch_max_movement =
            max(s_browser_touch_max_movement,
                max(movement_x, movement_y));

        s_browser_drag_x = current.x - s_browser_touch_start_x;
        return false;
    }

    s_browser_touch_tracking = false;
    if (s_browser_touch_max_movement >=
        UI_BROWSER_TAP_MOVE_THRESHOLD) {
        s_browser_tap_candidate_valid = false;
        // Defer cover changes until after the wake-only gesture check.
        if (s_browser_touch_started_in_list && abs(s_browser_drag_x) >= 32 &&
            2 * abs(s_browser_drag_x) >= s_browser_touch_max_movement) {
            const int steps = s_browser_touch_start_y < cinema::kStripTop ? 1 :
                (abs(s_browser_drag_x) + 60) / cinema::kPitch;
            swipe = s_browser_drag_x < 0 ? steps : -steps;
        }
        return false;
    }

    if (!s_browser_tap_candidate_valid) return false;

    tap = s_browser_tap_candidate;
    s_browser_tap_candidate_valid = false;
    return true;
}

void sync_touch_latch_to_current_state() {
    TouchPoint current;
    if (touch_driver_get_current_sample(current)) {
        touch_latch_sync(s_touch_was_active, current.active);
    }
}

void render_browser() {
    if (s_catalog_readable) s_browser.showCatalog(s_catalog);
    else s_browser.showCatalogError();
}

void apply_live_theme() {
    ui_theme_set_colors(
        s_preferences.accent_rgb,
        s_preferences.text_rgb,
        s_preferences.dim_rgb);
    hande_system_menu_set_accent(ui_theme_accent());
    hande_settings_set_accent(ui_theme_accent());
}

void set_theme_role_color(ThemeRole role, uint32_t rgb) {
    switch (role) {
        case ThemeRole::SIGNATURE:
            s_preferences.accent_rgb = rgb;
            break;
        case ThemeRole::TEXT:
            s_preferences.text_rgb = rgb;
            break;
        case ThemeRole::DIM:
            s_preferences.dim_rgb = rgb;
            break;
    }
}

uint32_t theme_role_color(ThemeRole role) {
    switch (role) {
        case ThemeRole::SIGNATURE: return s_preferences.accent_rgb;
        case ThemeRole::TEXT: return s_preferences.text_rgb;
        case ThemeRole::DIM: return s_preferences.dim_rgb;
    }
    return s_preferences.accent_rgb;
}

bool theme_colors_changed(const AppPreferences &before) {
    return before.accent_rgb != s_preferences.accent_rgb ||
           before.text_rgb != s_preferences.text_rgb ||
           before.dim_rgb != s_preferences.dim_rgb;
}

void publish_settings_snapshot() {
    const AppSettingsSnapshot snapshot{
        s_preferences.brightness_percent,
        s_preferences.accent_rgb,
        s_preferences.text_rgb,
        s_preferences.dim_rgb,
        s_play_mode,
        s_preferences.sort_descending,
        s_preferences.image_duration_seconds,
        s_preferences.transition_effect,
        s_preferences.sleep_timeout_minutes,
        s_preferences.night_mode_enabled,
        s_preferences.night_start_hour,
        s_preferences.night_end_hour,
        s_preferences.night_brightness,
        s_catalog.size(),
        sd_card_status(),
    };
    portENTER_CRITICAL(&s_settings_snapshot_mux);
    s_settings_snapshot = snapshot;
    portEXIT_CRITICAL(&s_settings_snapshot_mux);
}

bool get_local_time_hour(uint8_t &out_hour) {
    struct tm local;
    if (!hande_time_local(&local)) return false;  // clock or zone unknown: the schedule does not switch
    out_hour = static_cast<uint8_t>(local.tm_hour);
    return true;
}

bool is_in_night_window(uint8_t current_hour, uint8_t start_hour, uint8_t end_hour) {
    if (start_hour == end_hour) return false;
    if (start_hour > end_hour) {
        return current_hour >= start_hour || current_hour < end_hour;
    } else {
        return current_hour >= start_hour && current_hour < end_hour;
    }
}

uint8_t current_effective_brightness() {
    return s_night_mode_active ? s_preferences.night_brightness : s_preferences.brightness_percent;
}

bool apply_brightness(uint32_t value, bool persist) {
    const uint8_t brightness = static_cast<uint8_t>(min<uint32_t>(value, 100));
    const bool changed = brightness != s_preferences.brightness_percent;
    if (changed) {
        s_preferences.brightness_percent = brightness;
        if (!s_night_mode_active && !s_display_sleeping) {
            display_driver_set_brightness_percent(brightness);
        }
        publish_settings_snapshot();
    }
    if (persist) app_preferences_save(s_preferences);
    return changed;
}

bool apply_night_mode_config(bool enabled, uint8_t start_h, uint8_t end_h, uint8_t night_bri, bool persist) {
    s_preferences.night_mode_enabled = enabled;
    s_preferences.night_start_hour = min<uint8_t>(start_h, 23);
    s_preferences.night_end_hour = min<uint8_t>(end_h, 23);
    s_preferences.night_brightness = min<uint8_t>(night_bri, 100);
    uint8_t hour = 0;
    if (s_preferences.night_mode_enabled && get_local_time_hour(hour)) {
        s_night_mode_active = is_in_night_window(hour, s_preferences.night_start_hour, s_preferences.night_end_hour);
    } else {
        s_night_mode_active = false;
    }
    if (!s_display_sleeping) {
        display_driver_set_brightness_percent(current_effective_brightness());
    }
    publish_settings_snapshot();
    if (persist) app_preferences_save(s_preferences);
    return true;
}

uint32_t apply_theme_role(ThemeRole role, uint32_t color, bool persist) {
    const AppPreferences before = s_preferences;
    set_theme_role_color(role, color);
    s_preferences = app_preferences_sanitize(s_preferences);
    const bool changed = theme_colors_changed(before);
    if (changed) {
        apply_live_theme();
        publish_settings_snapshot();
    }
    if (persist) app_preferences_save(s_preferences);
    return theme_role_color(role);
}

bool apply_play_mode(PlayMode mode) {
    if (mode != PlayMode::SEQUENTIAL && mode != PlayMode::SHUFFLE &&
        mode != PlayMode::LOOP_ONE) {
        return false;
    }
    const bool changed = mode != s_play_mode;
    s_play_mode = mode;
    s_preferences.play_mode = mode;
    s_playlist.setMode(mode);
    app_preferences_save(s_preferences);
    if (changed) publish_settings_snapshot();
    return changed;
}

bool commit_sort(bool descending) {
    const bool changed = descending != s_preferences.sort_descending;
    s_preferences.sort_descending = descending;
    s_catalog.setSortDescending(descending);
    if (changed) s_browser.resetScroll();
    app_preferences_save(s_preferences);
    if (changed) publish_settings_snapshot();
    return changed;
}

bool apply_image_duration(uint32_t value, bool persist) {
    const uint8_t seconds = static_cast<uint8_t>(min<uint32_t>(
        max<uint32_t>(value, IMAGE_DURATION_MIN_SECONDS),
        IMAGE_DURATION_MAX_SECONDS));
    const bool changed = seconds != s_preferences.image_duration_seconds;
    s_preferences.image_duration_seconds = seconds;
    if (changed) publish_settings_snapshot();
    if (persist) app_preferences_save(s_preferences);
    return changed;
}

bool apply_transition_effect(TransitionEffect effect, bool persist) {
    const bool changed = effect != s_preferences.transition_effect;
    s_preferences.transition_effect = effect;
    if (changed) publish_settings_snapshot();
    if (persist) app_preferences_save(s_preferences);
    return changed;
}

bool apply_sleep_timeout(uint32_t minutes, bool persist) {
    const uint16_t val = static_cast<uint16_t>(min<uint32_t>(minutes, 360U));
    const bool changed = val != s_preferences.sleep_timeout_minutes;
    s_preferences.sleep_timeout_minutes = val;
    if (changed) publish_settings_snapshot();
    if (persist) app_preferences_save(s_preferences);
    return changed;
}

}  // namespace

// Framini settings only: photos, videos, other apps and saved networks stay.
bool framini_factory_reset() {
    if (!app_preferences_reset()) return false;
    s_preferences = app_preferences_defaults();
    s_play_mode = s_preferences.play_mode;
    s_playlist.setMode(s_play_mode);
    s_catalog.setSortDescending(s_preferences.sort_descending);
    cinema::invalidate();
    s_night_mode_active = false;
    display_driver_set_brightness_percent(s_preferences.brightness_percent);
    apply_live_theme();
    publish_settings_snapshot();
    return true;
}

// Framini's rows on the shared Settings screen (framini_settings.h): the web Settings page's apply functions.
FraminiDisplaySettings app_display_settings() {
    FraminiDisplaySettings s{};
    s.brightness_percent = s_preferences.brightness_percent;
    s.night_enabled = s_preferences.night_mode_enabled;
    s.night_start_hour = s_preferences.night_start_hour;
    s.night_end_hour = s_preferences.night_end_hour;
    s.night_brightness = s_preferences.night_brightness;
    s.sleep_timeout_minutes = s_preferences.sleep_timeout_minutes;
    return s;
}

void app_display_settings_apply(const FraminiDisplaySettings &s) {
    if (s.brightness_percent != s_preferences.brightness_percent) apply_brightness(s.brightness_percent, false);
    if (s.night_enabled != s_preferences.night_mode_enabled ||
        s.night_start_hour != s_preferences.night_start_hour ||
        s.night_end_hour != s_preferences.night_end_hour ||
        s.night_brightness != s_preferences.night_brightness) {
        apply_night_mode_config(s.night_enabled, s.night_start_hour, s.night_end_hour, s.night_brightness,
                                false);
    }
    if (s.sleep_timeout_minutes != s_preferences.sleep_timeout_minutes) {
        apply_sleep_timeout(s.sleep_timeout_minutes, false);
    }
    s_settings_dirty = true;
    s_settings_changed_ms = millis();
}

void app_reset_ui_preferences() {
    // The shared "Reset Framini?" confirmation, the same as from the
    // System Menu. Cancel returns to Settings.
    hande_system_menu_open_reset();
}

namespace {

void wake_for_system_menu() {
    s_last_activity_ms = millis();
    s_display_sleeping = false;
    // The physical recovery menu must remain visible even with brightness=0.
    const uint8_t brightness = current_effective_brightness();
    display_driver_set_brightness_percent(brightness < 20U ? 20U : brightness);
}

// ---- Auto-rotation (core hande_orientation) -------------------------------------------------------------------
// The UI turns when the board is stood on another edge, like every app. The tick runs only where the screen
// can be repainted at once: the main loop (LVGL screens repaint themselves: core invalidates them), between
// playback frames (orientation_service_playback repaints the frame), in the boot splash frames and on the activation
// screen. The playback overlay, transitions and the system menu draw directly and wait in their own loops, so they
// do not turn until they are done.

bool s_orientation_turned = false;  // set by on_commit, taken by the caller of the tick

bool orientation_veto() { return hande_touch_is_pressed(); }  // never under a finger (AGENTS.md)

void orientation_committed(uint8_t orientation) {
    s_orientation_turned = true;
    Serial.printf("[app] UI turned to %u degrees\n", static_cast<unsigned>(orientation) * 90U);
}

void orientation_init() {
    HandeOrientationConfig config;
    config.veto = orientation_veto;
    config.on_commit = orientation_committed;
    if (!hande_orientation_init(config)) Serial.println("[app] no IMU: the UI stays upright");
}

// Main loop: LVGL screens. True when the UI turned in this tick.
bool orientation_service() {
    hande_orientation_tick();
    const bool turned = s_orientation_turned;
    s_orientation_turned = false;
    return turned;
}

// Between playback frames: a turn clears the old picture (bars included) and draws the current frame upright.
void orientation_service_playback(const uint16_t *frame, int16_t x, int16_t y, int16_t w, int16_t h) {
    if (!orientation_service()) return;
    display_driver_clear(UI_COLOR_BLACK);
    if (frame != nullptr && w > 0 && h > 0) display_driver_push_be_rgb565(frame, x, y, w, h);
}

// ---- Settings (core/include/hande_settings.h) --------------------------------------------------------
// The one exception to the LVGL render-only contract: while the shared Settings screen is open,
// Framini runs LVGL every loop pass and feeds every touch sample to it (hande_settings_touch), so the list scrolls
// and the sliders drag like in every other app. Settings opens only from the library (browser or SD error
// screen), so no playback runs while it is open. On close the touch queue is flushed and the latch re-synced (no
// ghost tap on the library) and the library is repainted.

constexpr uint32_t kSettingsSaveDelayMs = 600;   // save once the user stops changing a value (no NVS write per step)
constexpr uint32_t kSettingsRefreshMs = 2000;    // Wi-Fi rows (the old WiFi page refreshed every second)

void save_device_settings() {
    if (!s_settings_dirty) return;
    s_settings_dirty = false;
    app_preferences_save(s_preferences);
}

// Hands one sample to Settings' input device (hande_settings_touch reads it at once, so quick taps are not lost).
// Panel coordinates: LVGL turns them itself when the UI is rotated.
void feed_settings_touch(bool pressed, int16_t x, int16_t y) {
    hande_settings_touch(pressed, x, y);
    s_settings_fed_pressed = pressed;
    s_settings_fed_x = x;
    s_settings_fed_y = y;
}

void open_settings() {
    s_settings_return_state = s_state;
    s_state = AppState::SETTINGS;
    s_browser_touch_tracking = false;
    s_browser_tap_candidate_valid = false;
    s_settings_dirty = false;
    s_settings_refreshed_ms = millis();
    touch_driver_flush();
    TouchPoint current;
    // The SD error screen acts on the touch-down: that finger is still on the gear, which is where Settings has
    // its close button. Wait for it to lift before LVGL sees anything.
    s_settings_wait_release = touch_driver_get_current_sample(current) && current.active;
    framini_settings_open();
    display_driver_lvgl_update();
}

// After hande_settings_close() (the close button, or an upload taking the screen): back to where it was opened.
void finish_settings_close(bool repaint) {
    if (s_state != AppState::SETTINGS) return;
    if (s_settings_fed_pressed) feed_settings_touch(false, s_settings_fed_x, s_settings_fed_y);
    save_device_settings();
    s_state = s_settings_return_state;
    s_last_activity_ms = millis();
    s_browser_touch_tracking = false;
    s_browser_tap_candidate_valid = false;
    touch_driver_flush();
    sync_touch_latch_to_current_state();
    if (!repaint) return;
    if (s_state == AppState::MOUNT_ERROR) s_browser.showMountError();
    else render_browser();
}

// One non-blocking pass while Settings is open. True while it owns the screen.
bool settings_service() {
    if (s_state != AppState::SETTINGS) return false;
    TouchPoint point;
    while (hande_settings_is_open() && touch_driver_get_sample(point)) {
        if (point.active) s_last_activity_ms = millis();
        if (s_display_sleeping) {
            // As in the library: the touch that wakes the panel is not a press.
            if (point.active) {
                s_display_sleeping = false;
                display_driver_set_brightness_percent(current_effective_brightness());
                touch_driver_flush();
                s_settings_wait_release = true;
            }
            break;
        }
        if (s_settings_wait_release) {
            if (point.active) continue;
            s_settings_wait_release = false;
        }
        feed_settings_touch(point.active, point.raw_x, point.raw_y);
    }
    if (!hande_settings_is_open()) {
        finish_settings_close(true);
        return false;
    }
    if (s_settings_dirty && millis() - s_settings_changed_ms >= kSettingsSaveDelayMs) save_device_settings();
    if (millis() - s_settings_refreshed_ms >= kSettingsRefreshMs) {
        s_settings_refreshed_ms = millis();
        hande_settings_refresh();
    }
    display_driver_lvgl_update();
    return true;
}

// Night schedule and display sleep timeout (also while Settings is open).
void update_display_schedule() {
    // Check night schedule periodically every 2 seconds
    static uint32_t s_seen_time_changes = 0;
    const uint32_t time_changes = hande_time_changes();
    if (millis() - s_last_night_check_ms >= 2000U || time_changes != s_seen_time_changes) {
        s_seen_time_changes = time_changes;
        s_last_night_check_ms = millis();
        if (s_preferences.night_mode_enabled) {
            uint8_t hour = 0;
            if (get_local_time_hour(hour)) {
                const bool should_be_night = is_in_night_window(hour, s_preferences.night_start_hour, s_preferences.night_end_hour);
                if (should_be_night != s_night_mode_active) {
                    s_night_mode_active = should_be_night;
                    if (!s_display_sleeping) {
                        display_driver_set_brightness_percent(current_effective_brightness());
                    }
                }
            }
        } else if (s_night_mode_active) {
            s_night_mode_active = false;
            if (!s_display_sleeping) {
                display_driver_set_brightness_percent(s_preferences.brightness_percent);
            }
        }
    }

    // Check for display sleep timeout if configured
    if (s_preferences.sleep_timeout_minutes > 0 && !s_display_sleeping &&
        s_state != AppState::PLAYING && s_state != AppState::RECEIVING_UPLOAD) {
        const uint32_t timeout_ms = static_cast<uint32_t>(s_preferences.sleep_timeout_minutes) * 60000U;
        if (millis() - s_last_activity_ms >= timeout_ms) {
            s_display_sleeping = true;
            display_driver_set_brightness_percent(0);
        }
    }
}

// System Menu hooks (core/include/hande_system_menu.h).
bool system_menu_operations_busy() {
    AppUploadSnapshot upload{};
    app_upload_get_snapshot(upload);
    return upload.active || wifi_system_transition_is_busy();
}

bool system_menu_begin_action() {
    // Atomically exclude both queued cloud work and an in-flight HTTP handler.
    // New HTTP requests are paused until the action completes or is refused.
    if (!wifi_system_transition_begin()) return false;
    AppUploadSnapshot upload{};
    app_upload_get_snapshot(upload);
    if (upload.active) {
        wifi_system_transition_end();
        return false;
    }
    return true;
}

// The hold ring appeared: the app stops acting on touches and playback holds
// at its safe frame boundary (app_poll_system_menu) until the menu closes.
void system_menu_on_open() {
    s_browser_touch_tracking = false;
    s_browser_tap_candidate_valid = false;
    s_playback_overlay_pending = false;
    // Settings must not keep a finger "down" under the menu.
    if (s_state == AppState::SETTINGS && s_settings_fed_pressed) {
        feed_settings_touch(false, s_settings_fed_x, s_settings_fed_y);
    }
    sync_touch_latch_to_current_state();
}

void system_menu_on_close() {
    s_last_activity_ms = millis();
    s_browser_touch_tracking = false;
    s_browser_tap_candidate_valid = false;
    s_playback_overlay_pending = false;
    touch_driver_flush();
    sync_touch_latch_to_current_state();
        display_driver_set_brightness_percent(current_effective_brightness());
    if (s_state == AppState::SETTINGS) {
        // A reset from the menu changed the values behind the rows; a finger still on the panel is not a press.
        hande_settings_refresh();
        s_settings_wait_release = true;
    }
    // Take the overlay off the panel now: playback repaints its frame next.
    display_driver_lvgl_render();
}

void system_menu_init() {
    HandeSystemMenuConfig config{};
    config.app_name = "Framini";
    config.accent = ui_theme_accent();
    config.reset_text = "Resets Framini settings.\nPhotos, videos and saved networks\nstay saved.";
    config.factory_reset = framini_factory_reset;
    config.wake_display = wake_for_system_menu;
    config.busy = system_menu_operations_busy;
    config.begin_action = system_menu_begin_action;
    config.end_action = wifi_system_transition_end;
    config.on_open = system_menu_on_open;
    config.on_close = system_menu_on_close;
    hande_system_menu_init(config);
}

// One non-blocking pass of the System Menu; call before the app touches
// LVGL or the touch queue. True while the hold ring or the menu owns the
// screen: every new tap went to the menu and LVGL was updated, so the caller
// must not act on touches or advance media this pass.
bool system_menu_service() {
    hande_system_menu_tick();
    if (!hande_system_menu_active()) return false;
    TouchPoint point;
    while (touch_driver_get_sample(point)) {
        if (touch_latch_update(s_touch_was_active, point.active)) {
            hande_system_menu_tap(point.x, point.y);
        }
    }
    if (hande_system_menu_active()) display_driver_lvgl_update();
    return true;
}

using AppSettingChangeMask = uint32_t;

constexpr AppSettingChangeMask setting_change_bit(AppSettingId id) {
    return 1U << static_cast<uint8_t>(id);
}

bool setting_changed(AppSettingChangeMask changes, AppSettingId id) {
    return (changes & setting_change_bit(id)) != 0;
}

bool theme_setting_changed(AppSettingChangeMask changes) {
    return setting_changed(changes, AppSettingId::THEME_SIGNATURE) ||
           setting_changed(changes, AppSettingId::THEME_TEXT) ||
           setting_changed(changes, AppSettingId::THEME_DIM);
}

void refresh_visible_settings(AppSettingChangeMask changes) {
    const bool reset =
        setting_changed(changes, AppSettingId::RESET_PREFERENCES);
    const bool theme_changed = theme_setting_changed(changes);
    if (s_state == AppState::BROWSER &&
        (reset || setting_changed(changes, AppSettingId::SORT_DESCENDING) ||
         setting_changed(changes, AppSettingId::CATALOG_REFRESH) ||
         theme_changed)) {
        if (reset ||
            setting_changed(changes, AppSettingId::SORT_DESCENDING)) {
            s_browser.resetScroll();
        }
        render_browser();
    } else if (s_state == AppState::SETTINGS) {
        // A web Settings change while the device screen is open: show the new values.
        hande_settings_refresh();
    } else if (s_state == AppState::RECEIVING_UPLOAD &&
               (reset || theme_changed)) {
        s_upload_screen_rendered = false;
        refresh_upload_screen();
    }
}

bool upload_snapshot_render_changed(const AppUploadSnapshot &snapshot) {
    return !s_upload_screen_rendered ||
        snapshot.generation != s_rendered_upload_snapshot.generation ||
        snapshot.received_bytes != s_rendered_upload_snapshot.received_bytes ||
        snapshot.total_bytes != s_rendered_upload_snapshot.total_bytes ||
        std::strcmp(snapshot.filename,
                    s_rendered_upload_snapshot.filename) != 0;
}

void refresh_upload_screen() {
    AppUploadSnapshot snapshot{};
    app_upload_get_snapshot(snapshot);
    if (snapshot.active) {
        if (snapshot.generation == s_dismissed_upload_generation ||
            s_state == AppState::PLAYING ||
            s_state == AppState::PLAYBACK_ERROR) {
            return;
        }
        if (s_state != AppState::RECEIVING_UPLOAD) {
            if (s_state == AppState::SETTINGS) {
                // As from the old settings pages: the upload screen takes over.
                hande_settings_close();
                finish_settings_close(false);
            }
            s_state = AppState::RECEIVING_UPLOAD;
            s_upload_screen_rendered = false;
            touch_driver_flush();
            sync_touch_latch_to_current_state();
        }
        if (upload_snapshot_render_changed(snapshot)) {
            menu_ui_show_video_upload(snapshot.filename,
                                      snapshot.received_bytes,
                                      snapshot.total_bytes);
            s_rendered_upload_snapshot = snapshot;
            s_upload_screen_rendered = true;
        }
        return;
    }

    if (s_state == AppState::RECEIVING_UPLOAD &&
        (!snapshot.complete ||
         s_catalog_refreshed_upload_generation == snapshot.generation)) {
        s_state = AppState::BROWSER;
        s_upload_screen_rendered = false;
        touch_driver_flush();
        sync_touch_latch_to_current_state();
        render_browser();
    }
}

void drain_settings_commands() {
    if (s_settings_queue == nullptr) return;
    AppSettingsCommand command{};
    AppSettingChangeMask changes = 0;
    for (uint8_t count = 0; count < SETTINGS_COMMANDS_PER_DRAIN; ++count) {
        if (xQueueReceive(s_settings_queue, &command, 0) != pdTRUE) break;

        bool changed = true;
        switch (command.id) {
            case AppSettingId::BRIGHTNESS:
                changed = apply_brightness(command.value, command.persist);
                break;
            case AppSettingId::THEME_SIGNATURE: {
                const AppPreferences before = s_preferences;
                apply_theme_role(
                    ThemeRole::SIGNATURE, command.value, command.persist);
                changed = theme_colors_changed(before);
                break;
            }
            case AppSettingId::THEME_TEXT: {
                const AppPreferences before = s_preferences;
                apply_theme_role(
                    ThemeRole::TEXT, command.value, command.persist);
                changed = theme_colors_changed(before);
                break;
            }
            case AppSettingId::THEME_DIM: {
                const AppPreferences before = s_preferences;
                apply_theme_role(
                    ThemeRole::DIM, command.value, command.persist);
                changed = theme_colors_changed(before);
                break;
            }
            case AppSettingId::PLAY_MODE:
                changed = apply_play_mode(
                    static_cast<PlayMode>(command.value));
                break;
            case AppSettingId::SORT_DESCENDING:
                changed = commit_sort(command.value != 0);
                break;
            case AppSettingId::IMAGE_DURATION:
                changed = apply_image_duration(
                    command.value, command.persist);
                break;
            case AppSettingId::TRANSITION_EFFECT:
                changed = apply_transition_effect(
                    static_cast<TransitionEffect>(command.value), command.persist);
                break;
            case AppSettingId::SLEEP_TIMEOUT:
                changed = apply_sleep_timeout(command.value, command.persist);
                break;
            case AppSettingId::NIGHT_MODE_CONFIG: {
                bool enabled = false;
                uint8_t start_h = 22, end_h = 7, bri = 10;
                decode_night_mode_config(command.value, enabled, start_h, end_h, bri);
                changed = apply_night_mode_config(enabled, start_h, end_h, bri, command.persist);
                break;
            }
            case AppSettingId::RESET_PREFERENCES:
                framini_factory_reset();
                break;
            case AppSettingId::CATALOG_REFRESH:
                // The HTTP owner task only requests this operation. Catalog,
                // snapshot, and UI work remain on the Arduino loop task.
                rescan(false, false);
                {
                    AppUploadSnapshot upload{};
                    app_upload_get_snapshot(upload);
                    if (!upload.active && upload.complete) {
                        s_catalog_refreshed_upload_generation =
                            upload.generation;
                    }
                }
                break;
            case AppSettingId::VIDEO_UPLOAD_STATE:
                // The snapshot carries the payload. This queue edge only
                // wakes lifecycle handling on the loop/UI task.
                refresh_upload_screen();
                break;
            default:
                changed = false;
                break;
        }
        if (changed) changes |= setting_change_bit(command.id);
    }
    if (changes != 0) refresh_visible_settings(changes);
}

void rescan(bool show_browser, bool reset_scroll) {
    Preferences storage;
    std::string active_playlist = "all";
    if (storage.begin("fm_player", true)) {
        active_playlist = storage.getString("playlist", "all").c_str();
        storage.end();
    }
    s_catalog_readable = s_catalog.scan(active_playlist);
    s_catalog.setSortDescending(s_preferences.sort_descending);
    cinema::invalidate();
    s_playlist.setMode(s_play_mode);
    if (reset_scroll) s_browser.resetScroll();
    publish_settings_snapshot();
    if (show_browser) render_browser();
}

}

bool app_settings_enqueue(const AppSettingsCommand &command) {
    if (s_settings_queue == nullptr) return false;
    switch (command.id) {
        case AppSettingId::BRIGHTNESS:
            if (command.value > 100) return false;
            break;
        case AppSettingId::THEME_SIGNATURE:
        case AppSettingId::THEME_TEXT:
        case AppSettingId::THEME_DIM:
            if (command.value > 0xFFFFFFU) return false;
            break;
        case AppSettingId::PLAY_MODE:
            if (command.value > static_cast<uint32_t>(PlayMode::LOOP_ONE)) {
                return false;
            }
            break;
        case AppSettingId::SORT_DESCENDING:
            if (command.value > 1) return false;
            break;
        case AppSettingId::IMAGE_DURATION:
            if (command.value < IMAGE_DURATION_MIN_SECONDS ||
                command.value > IMAGE_DURATION_MAX_SECONDS) {
                return false;
            }
            break;
        case AppSettingId::TRANSITION_EFFECT:
            if (command.value > static_cast<uint32_t>(TransitionEffect::RANDOM)) {
                return false;
            }
            break;
        case AppSettingId::SLEEP_TIMEOUT:
            if (command.value > 360) return false;
            break;
        case AppSettingId::NIGHT_MODE_CONFIG:
            break;
        case AppSettingId::RESET_PREFERENCES:
        case AppSettingId::CATALOG_REFRESH:
        case AppSettingId::VIDEO_UPLOAD_STATE:
            break;
        default:
            return false;
    }
    return xQueueSend(s_settings_queue, &command, pdMS_TO_TICKS(50)) == pdTRUE;
}

void app_drain_settings_commands() {
    drain_settings_commands();
}

void app_settings_get_snapshot(AppSettingsSnapshot &snapshot) {
    portENTER_CRITICAL(&s_settings_snapshot_mux);
    snapshot = s_settings_snapshot;
    portEXIT_CRITICAL(&s_settings_snapshot_mux);
}

void app_system_time_sync(uint32_t epoch, const char *zone) {
    hande_time_set_from_browser(static_cast<int64_t>(epoch), zone);
}

bool app_upload_publish_snapshot(const AppUploadSnapshot &snapshot,
                                 bool notify_state_change) {
    portENTER_CRITICAL(&s_settings_snapshot_mux);
    s_upload_snapshot = snapshot;
    s_upload_snapshot.filename[APP_UPLOAD_FILENAME_CAPACITY - 1] = '\0';
    portEXIT_CRITICAL(&s_settings_snapshot_mux);
    return !notify_state_change || app_settings_enqueue(
        {AppSettingId::VIDEO_UPLOAD_STATE, snapshot.generation, false});
}

void app_upload_get_snapshot(AppUploadSnapshot &snapshot) {
    portENTER_CRITICAL(&s_settings_snapshot_mux);
    snapshot = s_upload_snapshot;
    portEXIT_CRITICAL(&s_settings_snapshot_mux);
}

bool app_playback_trigger(const char *filename) {
    if (filename == nullptr) return false;
    std::strncpy(s_remote_trigger_filename, filename, sizeof(s_remote_trigger_filename) - 1);
    s_remote_trigger_filename[sizeof(s_remote_trigger_filename) - 1] = '\0';
    s_remote_trigger_pending.store(true);
    if (s_state == AppState::PLAYING) {
        s_remote_playback_command.store(PlaybackCommand::NEXT);
    }
    return true;
}

bool app_playback_control(PlaybackCommand command) {
    s_remote_playback_command.store(command);
    return true;
}

bool app_upload_hold_playback() {
    portENTER_CRITICAL(&s_upload_gate_mux);
    const bool newly_held = !s_upload_gate.hold_active();
    const bool running = s_upload_gate.begin_hold();
    portEXIT_CRITICAL(&s_upload_gate_mux);
    // Same path as /api/playback/control "stop": the player sees the command
    // at its next frame boundary on the loop task and releases the SD mutex.
    if (running) s_remote_playback_command.store(PlaybackCommand::STOP);
    if (newly_held) {
        Serial.printf("[app] video upload open: playback %s\n",
                      running ? "asked to stop" : "blocked");
    }
    return running;
}

void app_upload_release_playback() {
    portENTER_CRITICAL(&s_upload_gate_mux);
    const bool was_held = s_upload_gate.hold_active();
    s_upload_gate.end_hold();
    const bool resume = s_upload_gate.resume_pending();
    portEXIT_CRITICAL(&s_upload_gate_mux);
    if (was_held) {
        Serial.printf("[app] video upload closed: playback allowed%s\n",
                      resume ? ", interrupted item will resume" : "");
    }
}

void app_get_playback_status(char *out_filename, std::size_t capacity,
                             int &out_position, int &out_total, bool &out_playing) {
    // The HTTP task may read while the player switches files or exits.
    portENTER_CRITICAL(&s_settings_snapshot_mux);
    out_playing = s_playback_position > 0;
    out_position = s_playback_position;
    out_total = s_playback_total;
    if (out_filename != nullptr && capacity > 0) {
        const size_t limit = capacity < sizeof(s_playback_filename)
            ? capacity : sizeof(s_playback_filename);
        std::memcpy(out_filename, s_playback_filename, limit);
        out_filename[limit - 1] = '\0';
    }
    portEXIT_CRITICAL(&s_settings_snapshot_mux);
}

LV_FONT_DECLARE(font_audiowide_32);
LV_FONT_DECLARE(lv_ui_14);

constexpr uint32_t kSplashShowMs = 2600U;  // one full assembly, ending on the assembled logo

static void splash_frame() {
    orientation_service();  // a turn during the splash: hande_splash_tick redraws it rotated
    display_driver_lvgl_update();
    delay(15);
}

static void boot_status(const char *status, int progress) {
    if (!hande_splash_is_active()) {
        menu_ui_show_boot(status);
        return;
    }
    hande_splash_update(status, progress);
    hande_splash_tick();
    display_driver_lvgl_update();
}

// Before the first real screen: drops the splash and every tap made while it was up.
static void boot_splash_finish() {
    if (!hande_splash_is_active()) return;
    hande_splash_dismiss();
    display_driver_lvgl_update();
    touch_driver_flush();
    sync_touch_latch_to_current_state();  // a finger still down from the splash is not a new touch
}

static void startup_failed(const char *reason) {
    Serial.printf("[boot] unavailable: %s\n", reason);
    for (;;) delay(1000);
}

void app_setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\n[app] ESP32-S3 SD MJPEG player v1");
    if (s_settings_queue == nullptr) {
        s_settings_queue = xQueueCreate(
            SETTINGS_COMMAND_QUEUE_LENGTH, sizeof(AppSettingsCommand));
    }
    if (s_settings_queue == nullptr) {
        Serial.println("[app] settings command queue initialization failed");
        startup_failed("settings-queue");
    }
    s_playlist.setRandomSeed(static_cast<uint32_t>(micros()));

    if (!display_driver_init()) {
        Serial.println("[app] display initialization failed");
        startup_failed("display-init");
    }
    // The saved orientation reaches the panel before the first boot screen flushes.
    hande_orientation_restore_saved();
    menu_ui_show_boot("Starting display...");
    s_preferences = app_preferences_load();
    s_play_mode = s_preferences.play_mode;
    apply_live_theme();
    display_driver_set_brightness_percent(s_preferences.brightness_percent);
    publish_settings_snapshot();
    if (!i2c_mutex_init()) {
        Serial.println("[app] shared I2C mutex initialization failed");
        startup_failed("i2c-mutex");
    }
    if (!sd_mutex_init()) {
        Serial.println("[app] shared SD mutex initialization failed");
        startup_failed("sd-mutex");
    }
    if (!touch_driver_init() ||
        !touch_driver_wait_ready(750)) {
        display_driver_clear(UI_BOOT_BACKGROUND);
        display_driver_draw_warning_glyph(240, 178, 52, UI_BOOT_ERROR);
        display_driver_draw_text_centered(
            UI_SAFE_INSET, 225, SCREEN_WIDTH - 2 * UI_SAFE_INSET, 34,
            "Touch unavailable", UI_BOOT_TEXT_PRIMARY, DisplayFont::TITLE);
        display_driver_draw_text_centered(
            UI_SAFE_INSET, 275, SCREEN_WIDTH - 2 * UI_SAFE_INSET, 24,
            "Restart the player to try again", UI_BOOT_TEXT_SECONDARY,
            DisplayFont::SUPPORT);
        Serial.println("[app] touch initialization failed");
        startup_failed("touch-init");
    }
    orientation_init();  // after touch: the IMU shares its I2C bus (Wire) and lock
    // Shared time service: zone record + RTC (UTC) now, so the first clock is right; after Wire (touch) is up.
    // Initialize before optional SD startup, so recovery is available without
    // a card and from every settings/status page.
    hande_time_begin();
    system_menu_init();
    const HandeSplashConfig splash = {
        0xD5FF3F, "FRAMINI", &font_audiowide_32, "PHOTOS & VIDEO", &lv_ui_14,
        "Starting Framini...", &lv_ui_14, "v" FIRMWARE_VERSION_STRING, &kSplashEmblem,
    };
    hande_splash_show(nullptr, splash);
    display_driver_lvgl_update();
    wifi_begin();  // Offline until the owner opens a local management session.
    battery_manager_init();
    boot_status("Checking SD card...", 50);
    if (!sd_card_mount()) {
        s_state = AppState::MOUNT_ERROR;
        publish_settings_snapshot();
        boot_splash_finish();
        s_browser.showMountError();
        return;
    }
    boot_status("Scanning /videos...", 75);
    rescan(false, true);
    hande_splash_play_until(kSplashShowMs, splash_frame);
    hande_splash_update(nullptr, 100);
    boot_splash_finish();
    render_browser();
    s_last_activity_ms = millis();
    s_display_sleeping = false;
    s_state = AppState::BROWSER;
}

void app_loop() {
    hande_time_loop();  // RTC write after an SNTP answer
    drain_settings_commands();
    // Non-blocking: Wi-Fi and settings keep running every pass while the
    // menu is open; nothing below (touch, playback start, screens) does.
    if (system_menu_service()) {
        delay(2);
        return;
    }
    orientation_service();  // LVGL screens (library, Settings, menus) repaint on the next lv_timer_handler
    if (settings_service()) {
        battery_manager_update();
        update_display_schedule();
        delay(2);
        return;
    }
    refresh_upload_screen();
    battery_manager_update();
    if (s_state == AppState::BROWSER) {
        static uint32_t s_last_browser_tick_ms = 0;
        if (millis() - s_last_browser_tick_ms >= 500U) {
            s_last_browser_tick_ms = millis();
            s_browser.updateClock();
            s_browser.updateBattery();
        }
    }
    display_driver_lvgl_update();

    if (s_state == AppState::PLAYING || s_state == AppState::RECEIVING_UPLOAD) {
        s_last_activity_ms = millis();
    }

    update_display_schedule();

    if (s_state == AppState::BROWSER && s_catalog_readable &&
        millis() - s_sd_presence_probed_ms >=
            UI_SD_PRESENCE_PROBE_INTERVAL_MS) {
        s_sd_presence_probed_ms = millis();
        if (sd_mutex_lock(2)) {
            static uint8_t sector[512];
            const bool present = SD.readRAW(sector, 0);
            sd_mutex_unlock();
            if (present) {
                s_sd_presence_probe_failures = 0;
            } else if (++s_sd_presence_probe_failures >=
                       UI_SD_PRESENCE_PROBE_FAILURE_THRESHOLD) {
                // The card is gone: show the same screen as a boot without
                // a card; its "Try again" remounts and rescans.
                Serial.println("[sd] card removed (presence probe failed)");
                sd_card_mark_removed();
                s_catalog_readable = false;
                s_catalog.clear();
                s_state = AppState::MOUNT_ERROR;
                publish_settings_snapshot();
                s_browser.showMountError();
            }
        }
    }

    TouchPoint tap;
    int swipe = 0;
    const bool tap_ready = s_state == AppState::BROWSER
        ? next_browser_tap(tap, swipe)
        : next_tap(tap);
    if (s_state == AppState::BROWSER) {
        char resume_name[UploadPlaybackGate::kNameCapacity];
        portENTER_CRITICAL(&s_upload_gate_mux);
        const bool resume = s_upload_gate.take_resume(resume_name,
                                                      sizeof(resume_name));
        portEXIT_CRITICAL(&s_upload_gate_mux);
        if (resume) {
            Serial.println("[app] resuming playback");
            app_playback_trigger(resume_name);
        }
    }
    const bool remote_trigger = (s_state == AppState::BROWSER && s_remote_trigger_pending.load());

    if (tap_ready || remote_trigger || swipe) {
        s_last_activity_ms = millis();
        if (s_display_sleeping) {
            s_display_sleeping = false;
            display_driver_set_brightness_percent(current_effective_brightness());
            touch_driver_flush();
            if (tap_ready || swipe) {
                // First touch only wakes the sleeping display
                delay(2);
                return;
            }
        }
    }

    if (swipe && !remote_trigger) {
        s_browser.select(s_catalog, s_browser.selected() + swipe);
        return;
    }
    if (!tap_ready && !remote_trigger) {
        delay(2);
        return;
    }

    if (s_state == AppState::MOUNT_ERROR) {
        const BrowserHit hit = s_browser.hitTest(tap.x, tap.y, s_catalog);
        if (hit.action == BrowserAction::OPEN_SETTINGS) {
            open_settings();
        } else if (hit.action == BrowserAction::REFRESH ||
                   hit.action == BrowserAction::RETRY_MOUNT) {
            if (sd_card_retry()) {
                rescan();
                s_state = AppState::BROWSER;
            } else {
                s_browser.showMountError();
            }
        }
        return;
    }

    if (s_state == AppState::RECEIVING_UPLOAD) {
        const MenuHit hit =
            menu_ui_hit_test(MenuPage::VIDEO_UPLOAD, tap.x, tap.y);
        if (hit.action == MenuAction::DISMISS_UPLOAD) {
            AppUploadSnapshot upload{};
            app_upload_get_snapshot(upload);
            s_dismissed_upload_generation = upload.generation;
            s_state = AppState::BROWSER;
            s_upload_screen_rendered = false;
            render_browser();
        }
        return;
    }

    if (s_state != AppState::BROWSER) return;

    std::size_t target_play_index = 0;
    bool should_play = false;
    bool tapped_file = false;

    if (remote_trigger) {
        s_remote_trigger_pending.store(false);
        for (std::size_t i = 0; i < s_catalog.size(); ++i) {
            const std::string &p = s_catalog.at(i);
            const char *slash = std::strrchr(p.c_str(), '/');
            const char *name = slash ? slash + 1 : p.c_str();
            if (std::strcmp(name, s_remote_trigger_filename) == 0 ||
                p == s_remote_trigger_filename) {
                target_play_index = i;
                should_play = true;
                break;
            }
        }
    } else if (tap_ready) {
        const BrowserHit hit = s_browser.hitTest(tap.x, tap.y, s_catalog);
        if (hit.action == BrowserAction::REFRESH ||
            hit.action == BrowserAction::RETRY_MOUNT) {
            if (s_catalog_readable) {
                rescan();
            } else if (sd_card_retry()) {
                s_sd_presence_probe_failures = 0;
                rescan();
            }
            return;
        }
        if (hit.action == BrowserAction::OPEN_SETTINGS) {
            open_settings();
            return;
        }
        if (hit.action == BrowserAction::PREVIEW) {
            s_browser.select(s_catalog, static_cast<int>(hit.file_index));
            return;
        }
        if (hit.action == BrowserAction::SELECT_FILE) {
            target_play_index = hit.file_index;
            should_play = true;
            tapped_file = true;
        }
    }

    if (!should_play) return;

    AppUploadSnapshot upload{};
    app_upload_get_snapshot(upload);
    if (upload.active &&
        upload.generation != s_dismissed_upload_generation) {
        refresh_upload_screen();
        return;
    }

    portENTER_CRITICAL(&s_upload_gate_mux);
    const bool playback_allowed = s_upload_gate.try_begin_playback();
    portEXIT_CRITICAL(&s_upload_gate_mux);
    if (!playback_allowed) {
        // An upload session is open (its screen may have been dismissed):
        // playback would starve it of the SD card. Show the upload again.
        Serial.println("[app] playback refused while a video upload is open");
        s_dismissed_upload_generation = 0;
        refresh_upload_screen();
        if (s_state == AppState::BROWSER) render_browser();
        return;
    }
    if (!wifi_playback_begin()) {
        portENTER_CRITICAL(&s_upload_gate_mux);
        s_upload_gate.end_playback();
        portEXIT_CRITICAL(&s_upload_gate_mux);
        Serial.println("[app] playback refused during a system action");
        render_browser();
        return;
    }

    if (tapped_file) {
        // Highlight the play button only now: a refused tap must not leave it lit.
        s_browser.showFilePressed(s_catalog, target_play_index);
        delay(UI_PRESS_FEEDBACK_MS);
    }

    s_playlist.start(target_play_index, s_catalog.size());
    s_state = AppState::PLAYING;
    bool first_video = true;
    bool forward_direction = true;
    bool rescan_after_playback_error = false;
    std::string previous_path = "";
    s_player.reset_hold_frame();

    for (;;) {
        const std::size_t current_index = s_playlist.currentIndex();
        s_browser.remember(static_cast<int>(current_index));
        const std::string current_path = s_catalog.at(current_index);
        const MediaType current_type = s_catalog.typeAt(current_index);
        const bool same_file = (previous_path == current_path);
        const TransitionEffect eff = (same_file || first_video)
            ? TransitionEffect::CUT
            : s_preferences.transition_effect;

        // On auto-advance, keep the final frame visible while the next file is
        // opened and decoded. Its first frame replaces the previous frame
        // directly, including when the playlist wraps to its first item.
        touch_driver_flush();
        s_touch_was_active = true;
        s_playback_overlay_pending = false;
        const char *playing_name = path_basename(current_path.c_str());
        portENTER_CRITICAL(&s_settings_snapshot_mux);
        std::strncpy(s_playback_filename, playing_name, sizeof(s_playback_filename) - 1);
        s_playback_filename[sizeof(s_playback_filename) - 1] = '\0';
        s_playback_position = static_cast<int>(current_index + 1);
        s_playback_total = static_cast<int>(s_catalog.size());
        portEXIT_CRITICAL(&s_settings_snapshot_mux);
        const PlaybackResult result = s_player.play(
            current_path.c_str(), current_type,
            s_preferences.image_duration_seconds,
            eff,
            forward_direction,
            playback_control_requested);
        portENTER_CRITICAL(&s_settings_snapshot_mux);
        std::memset(s_playback_filename, 0, sizeof(s_playback_filename));
        s_playback_position = s_playback_total = 0;
        portEXIT_CRITICAL(&s_settings_snapshot_mux);
        Serial.printf("[app] playback ended: %s\n", playback_result_message(result));
        touch_driver_flush();
        if (result == PlaybackResult::END_OF_FILE || result == PlaybackResult::NEXT_REQUESTED || result == PlaybackResult::PREV_REQUESTED) {
            previous_path = current_path;
        } else {
            previous_path = "";
            s_player.reset_hold_frame();
        }

        // A video upload opened: stop here (no auto-advance, no queued
        // trigger) so the upload gets the SD card; remember what played.
        portENTER_CRITICAL(&s_upload_gate_mux);
        const bool upload_interrupt = s_upload_gate.interrupt_for_upload(
            path_basename(current_path.c_str()));
        portEXIT_CRITICAL(&s_upload_gate_mux);
        if (upload_interrupt) {
            Serial.println("[app] playback stopped for a video upload");
            s_remote_trigger_pending.store(false);
            break;
        }

        bool changed_video = false;
        const char *change_label = nullptr;
        if (s_remote_trigger_pending.load()) {
            s_remote_trigger_pending.store(false);
            for (std::size_t i = 0; i < s_catalog.size(); ++i) {
                const std::string &p = s_catalog.at(i);
                const char *slash = std::strrchr(p.c_str(), '/');
                const char *name = slash ? slash + 1 : p.c_str();
                if (std::strcmp(name, s_remote_trigger_filename) == 0 ||
                    p == s_remote_trigger_filename) {
                    s_playlist.start(i, s_catalog.size());
                    changed_video = true;
                    change_label = "remote-trigger";
                    forward_direction = true;
                    break;
                }
            }
        }
        if (!changed_video) {
            if (result == PlaybackResult::END_OF_FILE) {
                changed_video = s_playlist.advance(s_catalog.size());
                change_label = "auto-advance";
                forward_direction = true;
            } else if (result == PlaybackResult::NEXT_REQUESTED) {
                changed_video = s_playlist.selectNext(s_catalog.size());
                change_label = "next";
                forward_direction = true;
            } else if (result == PlaybackResult::PREV_REQUESTED) {
                changed_video = s_playlist.selectPrevious(s_catalog.size());
                change_label = "previous";
                forward_direction = false;
            }
        }
        if (changed_video) {
            Serial.printf("[app] playback transition: %s\n", change_label ? change_label : "media change");
            first_video = false;
            continue;
        }

        if (result != PlaybackResult::STOPPED &&
            result != PlaybackResult::END_OF_FILE &&
            result != PlaybackResult::NEXT_REQUESTED &&
            result != PlaybackResult::PREV_REQUESTED) {
            reset_overlay_browse_mode();
            s_state = AppState::PLAYBACK_ERROR;
            menu_ui_show_playback_error(
                current_path, playback_error_message(result));
            rescan_after_playback_error =
                result == PlaybackResult::OPEN_FAILED ||
                result == PlaybackResult::IO_ERROR;
            const uint32_t error_started = millis();
            bool dismissed = false;
            while (!dismissed && millis() - error_started < 3000U) {
                if (app_poll_system_menu()) continue;
                display_driver_lvgl_update();
                TouchPoint error_tap;
                if (next_tap(error_tap)) {
                    const MenuHit error_hit = menu_ui_hit_test(
                        MenuPage::PLAYBACK_ERROR, error_tap.x, error_tap.y);
                    dismissed =
                        error_hit.action == MenuAction::RETURN_TO_LIBRARY;
                }
                delay(2);
            }
        }
        break;
    }
    reset_overlay_browse_mode();
    wifi_playback_end();
    portENTER_CRITICAL(&s_upload_gate_mux);
    s_upload_gate.end_playback();
    portEXIT_CRITICAL(&s_upload_gate_mux);
    // Drop a command that arrived as playback ended (e.g. an upload's stop)
    // so it cannot cancel the next playback on its first frame.
    s_remote_playback_command.store(PlaybackCommand::NONE);
    touch_driver_flush();
    sync_touch_latch_to_current_state();
    s_state = AppState::BROWSER;
    if (rescan_after_playback_error) {
        rescan();
    } else {
        render_browser();
    }
}

bool app_poll_system_menu() {
    if (!system_menu_service()) return false;
    // Playback sits at a safe frame boundary (no SD mutex held) and stays
    // paused here until the menu closes; its network owner keeps running.
    do {
        drain_settings_commands();
        delay(5);
    } while (system_menu_service());
    return true;
}

bool app_matching_icons() { return s_preferences.match_icons; }
void app_save_theme(uint32_t rgb, bool match_icons) {
    s_preferences.match_icons = match_icons;
    apply_theme_role(ThemeRole::SIGNATURE, rgb, true);
}
