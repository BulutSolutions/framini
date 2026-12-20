#include "app_preferences.h"
#include "ui_theme.h"

#include <Preferences.h>

namespace {
constexpr char kNamespace[] = "fm_player";
constexpr uint8_t kDefaultBrightness = 80;

PlayMode valid_mode(uint8_t value) {
    switch (static_cast<PlayMode>(value)) {
        case PlayMode::SEQUENTIAL:
        case PlayMode::SHUFFLE:
        case PlayMode::LOOP_ONE:
            return static_cast<PlayMode>(value);
    }
    return PlayMode::SEQUENTIAL;
}

TransitionEffect valid_transition(uint8_t value) {
    switch (static_cast<TransitionEffect>(value)) {
        case TransitionEffect::CUT:
        case TransitionEffect::SLIDE:
        case TransitionEffect::VSLIDE:
        case TransitionEffect::CROSSFADE:
        case TransitionEffect::FADE_BLACK:
        case TransitionEffect::CIRCLE_WIPE:
        case TransitionEffect::CURTAIN:
        case TransitionEffect::RANDOM:
            return static_cast<TransitionEffect>(value);
    }
    return TransitionEffect::SLIDE;
}
}

AppPreferences app_preferences_load() {
    Preferences storage;
    AppPreferences result = app_preferences_defaults();
    if (!storage.begin(kNamespace, true)) return result;
    result.play_mode = valid_mode(storage.getUChar("play-mode", 0));
    result.match_icons = storage.getBool("icons", false);
    result.sort_descending = storage.getBool("sort-desc", false);
    result.brightness_percent =
        storage.getUChar("brightness", kDefaultBrightness);
    const bool has_text = storage.isKey("text");
    const bool has_dim = storage.isKey("dim");
    const uint32_t stored_accent =
        storage.getUInt("accent", UI_THEME_DEFAULT_ACCENT);
    // Accent-only installations used the legacy preset encoding. Once either
    // of the new role keys exists, accent is an independent live RGB value.
    result.accent_rgb = has_text || has_dim
        ? stored_accent
        : ui_theme_accent_from_stored_value(stored_accent);
    const std::size_t preset = ui_theme_palette_index_for_accent(
        ui_theme_sanitize_accent(result.accent_rgb));
    const UiThemePalette &fallback = UI_THEME_PALETTES[preset];
    result.text_rgb = has_text
        ? storage.getUInt("text", fallback.text)
        : fallback.text;
    result.dim_rgb = has_dim
        ? storage.getUInt("dim", fallback.text_dim)
        : fallback.text_dim;
    result.image_duration_seconds = storage.getUChar(
        "image-seconds", IMAGE_DURATION_DEFAULT_SECONDS);
    result.transition_effect = valid_transition(
        storage.getUChar("transition", static_cast<uint8_t>(TRANSITION_EFFECT_DEFAULT)));
    result.sleep_timeout_minutes = storage.getUShort("sleep-timeout", 0);
    result.night_mode_enabled = storage.getBool("night-on", false);
    result.night_start_hour = storage.getUChar("night-start", 22);
    result.night_end_hour = storage.getUChar("night-end", 7);
    result.night_brightness = storage.getUChar("night-bri", 10);
    result.timezone_offset_minutes = storage.getShort("tz-offset", 0);
    storage.end();
    return app_preferences_sanitize(result);
}

AppPreferences app_preferences_defaults() {
    return {
        PlayMode::SEQUENTIAL,
        false,
        kDefaultBrightness,
        UI_THEME_DEFAULT_ACCENT,
        UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].text,
        UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].text_dim,
        IMAGE_DURATION_DEFAULT_SECONDS,
        TRANSITION_EFFECT_DEFAULT,
        0,
        false,
        22,
        7,
        10,
        0,
    };
}

AppPreferences app_preferences_sanitize(const AppPreferences &preferences) {
    AppPreferences result = preferences;
    result.play_mode = valid_mode(static_cast<uint8_t>(result.play_mode));
    result.accent_rgb = ui_theme_sanitize_accent(result.accent_rgb);
    result.transition_effect = valid_transition(static_cast<uint8_t>(result.transition_effect));
    if (result.brightness_percent > 100) {
        result.brightness_percent = kDefaultBrightness;
    }
    if (result.image_duration_seconds < IMAGE_DURATION_MIN_SECONDS) {
        result.image_duration_seconds = IMAGE_DURATION_MIN_SECONDS;
    } else if (result.image_duration_seconds > IMAGE_DURATION_MAX_SECONDS) {
        result.image_duration_seconds = IMAGE_DURATION_MAX_SECONDS;
    }
    if (result.sleep_timeout_minutes > 360) {
        result.sleep_timeout_minutes = 0;
    }
    if (result.night_start_hour > 23) result.night_start_hour = 22;
    if (result.night_end_hour > 23) result.night_end_hour = 7;
    if (result.night_brightness > 100) result.night_brightness = 10;
    if (result.timezone_offset_minutes < -840 || result.timezone_offset_minutes > 840) {
        result.timezone_offset_minutes = 0;
    }
    return result;
}

void app_preferences_save(const AppPreferences &preferences) {
    Preferences storage;
    if (!storage.begin(kNamespace, false)) return;
    storage.putUChar("play-mode", static_cast<uint8_t>(preferences.play_mode));
    storage.putBool("sort-desc", preferences.sort_descending);
    storage.putBool("icons", preferences.match_icons);
    storage.putUChar("brightness", preferences.brightness_percent);
    storage.putUInt("accent", preferences.accent_rgb);
    storage.putUInt("text", preferences.text_rgb);
    storage.putUInt("dim", preferences.dim_rgb);
    storage.putUChar("image-seconds", preferences.image_duration_seconds);
    storage.putUChar("transition", static_cast<uint8_t>(preferences.transition_effect));
    storage.putUShort("sleep-timeout", preferences.sleep_timeout_minutes);
    storage.putBool("night-on", preferences.night_mode_enabled);
    storage.putUChar("night-start", preferences.night_start_hour);
    storage.putUChar("night-end", preferences.night_end_hour);
    storage.putUChar("night-bri", preferences.night_brightness);
    storage.end();
}

bool app_preferences_reset() {
    Preferences storage;
    if (!storage.begin(kNamespace, false)) return false;
    const bool cleared = storage.clear();
    storage.end();
    return cleared;
}
