#include "framini_settings.h"

#include "config.h"
#include "hande_settings.h"

#include "qrcodegen.h"
#include "sd_card.h"
#include "ui_theme.h"
#include "wifi_manager.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <esp_heap_caps.h>
#include <lvgl.h>

// Framini's rows on the shared Settings screen. Replaces the old hand-drawn pages of menu_ui.cpp
// (Settings list, WiFi, Web interface, About). Hub tiles: Videos, Web upload, then core's Display (rows from here),
// Wi-Fi and About with display and UI engine information.

namespace {

constexpr uint32_t kTextSecondary = 0xD0D7DE;  // AMOLED anti-halation secondary text (core's token)
constexpr uint32_t kTextMuted = 0x9DA7B5;      // core's muted token: details under a row
constexpr uint32_t kSurfaceControl = 0x0C0E14;  // inside of a button (fill = interactive)
constexpr uint32_t kSurfacePressed = 0x141720;  // a button while pressed

// ---- DISPLAY ---------------------------------------------------------------------------------------------

constexpr uint16_t kSleepMinutes[] = {0, 1, 5, 15, 30, 60};  // the web page's "Display sleep timer" pills
constexpr const char *kSleepLabels[] = {"Never", "1 min", "5 min", "15 min", "30 min", "1 hour"};
constexpr int32_t kSleepCount = static_cast<int32_t>(sizeof(kSleepMinutes) / sizeof(kSleepMinutes[0]));

const char *percent_text(int32_t value, char *buf, size_t len) {
    std::snprintf(buf, len, "%ld%%", static_cast<long>(value));
    return buf;
}

const char *hour_text(int32_t value, char *buf, size_t len) {
    std::snprintf(buf, len, "%02ld:00", static_cast<long>(value));
    return buf;
}

const char *sleep_text(int32_t index, char *buf, size_t len) {
    std::snprintf(buf, len, "%s", kSleepLabels[std::min<int32_t>(std::max<int32_t>(index, 0), kSleepCount - 1)]);
    return buf;
}

int32_t brightness_get() { return app_display_settings().brightness_percent; }
void brightness_set(int32_t value) {
    FraminiDisplaySettings s = app_display_settings();
    s.brightness_percent = static_cast<uint8_t>(value);
    app_display_settings_apply(s);
}

bool night_get() { return app_display_settings().night_enabled; }
void night_set(bool on) {
    FraminiDisplaySettings s = app_display_settings();
    s.night_enabled = on;
    app_display_settings_apply(s);
}

int32_t night_start_get() { return app_display_settings().night_start_hour; }
void night_start_set(int32_t hour) {
    FraminiDisplaySettings s = app_display_settings();
    s.night_start_hour = static_cast<uint8_t>(hour);
    app_display_settings_apply(s);
}

int32_t night_end_get() { return app_display_settings().night_end_hour; }
void night_end_set(int32_t hour) {
    FraminiDisplaySettings s = app_display_settings();
    s.night_end_hour = static_cast<uint8_t>(hour);
    app_display_settings_apply(s);
}

int32_t night_brightness_get() { return app_display_settings().night_brightness; }
void night_brightness_set(int32_t value) {
    FraminiDisplaySettings s = app_display_settings();
    s.night_brightness = static_cast<uint8_t>(value);
    app_display_settings_apply(s);
}

// A stored value that is not one of the options (an older or hand-made setting) shows as the nearest option at or
// above it, so the screen never claims a shorter timeout than the one in effect.
int32_t sleep_get() {
    const uint16_t minutes = app_display_settings().sleep_timeout_minutes;
    for (int32_t i = 0; i < kSleepCount; ++i) {
        if (kSleepMinutes[i] >= minutes) return i;
    }
    return kSleepCount - 1;
}
void sleep_set(int32_t index) {
    FraminiDisplaySettings s = app_display_settings();
    s.sleep_timeout_minutes = kSleepMinutes[std::min<int32_t>(std::max<int32_t>(index, 0), kSleepCount - 1)];
    app_display_settings_apply(s);
}

// ---- WEB UPLOAD ------------------------------------------------------------------------------------------

constexpr int kQrMaxVersion = 5;
constexpr int kQrQuietZoneModules = 4;
// ~200 px still scans (AMOLED standard R7): the upload URL is QR version 3 (37 modules with the quiet zone), so
// 5 px modules; the largest version 5 code still gets 4 px.
constexpr int kQrMaximumCanvasSize = 200;
uint16_t *s_qr_buffer = nullptr;  // kept between openings (PSRAM first), as the old Web interface page did
std::size_t s_qr_buffer_pixel_capacity = 0;

bool ensure_qr_buffer(std::size_t pixel_count) {
    if (s_qr_buffer != nullptr && s_qr_buffer_pixel_capacity >= pixel_count) return true;
    if (s_qr_buffer != nullptr) {
        heap_caps_free(s_qr_buffer);
        s_qr_buffer = nullptr;
        s_qr_buffer_pixel_capacity = 0;
    }
    const std::size_t bytes = pixel_count * sizeof(uint16_t);
    s_qr_buffer = static_cast<uint16_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s_qr_buffer == nullptr) {
        s_qr_buffer = static_cast<uint16_t *>(heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (s_qr_buffer == nullptr) return false;
    s_qr_buffer_pixel_capacity = pixel_count;
    return true;
}

// The QR code of the old Web interface page: black modules on white with a 4-module quiet zone, at most 200 px.
lv_obj_t *add_qr_code(lv_obj_t *parent, const char *text) {
    if (text == nullptr || text[0] == '\0') return nullptr;
    uint8_t temporary[qrcodegen_BUFFER_LEN_FOR_VERSION(kQrMaxVersion)];
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(kQrMaxVersion)];
    if (!qrcodegen_encodeText(text, temporary, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, kQrMaxVersion,
                              qrcodegen_Mask_AUTO, true)) {
        return nullptr;
    }
    const int qr_modules = qrcodegen_getSize(qr);
    const int total_modules = qr_modules + 2 * kQrQuietZoneModules;
    const int scale = kQrMaximumCanvasSize / total_modules;
    if (scale <= 0) return nullptr;
    const int canvas_size = total_modules * scale;
    const std::size_t pixel_count = static_cast<std::size_t>(canvas_size) * canvas_size;
    if (!ensure_qr_buffer(pixel_count)) return nullptr;

    const uint16_t light = ui_color_rgb565(UI_COLOR_WHITE);
    const uint16_t dark = ui_color_rgb565(UI_COLOR_BLACK);
    std::fill_n(s_qr_buffer, pixel_count, light);
    for (int module_y = 0; module_y < qr_modules; ++module_y) {
        for (int module_x = 0; module_x < qr_modules; ++module_x) {
            if (!qrcodegen_getModule(qr, module_x, module_y)) continue;
            const int left = (module_x + kQrQuietZoneModules) * scale;
            const int top = (module_y + kQrQuietZoneModules) * scale;
            for (int y = top; y < top + scale; ++y) {
                std::fill_n(s_qr_buffer + static_cast<std::size_t>(y) * canvas_size + left, scale, dark);
            }
        }
    }
    lv_obj_t *canvas = lv_canvas_create(parent);
    lv_canvas_set_buffer(canvas, s_qr_buffer, canvas_size, canvas_size, LV_COLOR_FORMAT_RGB565);
    lv_obj_remove_flag(canvas, LV_OBJ_FLAG_SCROLLABLE);
    return canvas;
}

lv_obj_t *add_text(lv_obj_t *parent, const char *text, uint32_t rgb) {
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(rgb), 0);
    return label;
}

// kCustom: the QR code and the address under it, as the old Web interface page showed them.
void build_web_qr(lv_obj_t *box) {
    char url[128] = {};
    if (!wifi_web_get_qr_payload(url, sizeof(url))) return;
    char info[192] = {};
    wifi_web_get_info(info, sizeof(info));
    add_text(box, info, kTextSecondary);
    lv_obj_t *centre = lv_obj_create(box);
    lv_obj_remove_style_all(centre);
    lv_obj_remove_flag(centre, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(centre, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(centre, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(centre, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(centre, 8, 0);
    if (add_qr_code(centre, url) == nullptr) {
        lv_obj_t *failure = lv_label_create(centre);
        lv_label_set_text(failure, "QR code unavailable");
        lv_obj_set_style_text_font(failure, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(failure, lv_color_hex(UI_COLOR_ERROR), 0);
    }
    lv_obj_t *address = lv_label_create(centre);
    lv_label_set_text(address, wifi_web_mode() == WifiWebMode::HOTSPOT ? "Join this network, then open 192.168.4.1" : url);
    lv_obj_set_width(address, LV_PCT(100));
    lv_label_set_long_mode(address, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(address, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(address, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(address, lv_color_hex(kTextSecondary), 0);
}

bool wifi_connected() { return wifi_is_connected(); }
bool can_open() { return !wifi_web_is_active(); }
bool can_close() { return wifi_web_is_active(); }
void start_manager() { wifi_web_open(); }
void start_hotspot() { wifi_web_open(true); }
void stop_manager() { wifi_web_close(); }
const char *web_status(char *buf, size_t len) {
    if (wifi_is_connected()) {
        std::snprintf(buf, len, "http://%s", wifi_get_ip());
        return buf;
    }
    if (wifi_web_mode() == WifiWebMode::STARTING) return "Connecting...";
    if (wifi_web_mode() == WifiWebMode::STOPPING) return "Closing...";
    if (wifi_web_mode() == WifiWebMode::ERROR) return "Offline. Retry";
    return "Offline";
}
const char *network_status() {
    switch (wifi_web_mode()) {
        case WifiWebMode::HOTSPOT: return "Private hotspot";
        case WifiWebMode::LAN: return nullptr;
        case WifiWebMode::STARTING: return "Connecting...";
        case WifiWebMode::STOPPING: return "Closing...";
        default: return "Offline";
    }
}

// ---- VIDEO / ABOUT FRAMINI -------------------------------------------------------------------------------

const char *video_source_text(char *buf, size_t len) {
    std::snprintf(buf, len, "%s",
                  sd_card_status() == SdStatus::MOUNTED ? "SD card /videos" : "SD card unavailable");
    return buf;
}
// The hub tile's shorter form (the tile's second line has room for ~16 characters).
const char *video_summary(char *buf, size_t len) {
    std::snprintf(buf, len, "%s", sd_card_status() == SdStatus::MOUNTED ? "SD card /videos" : "SD unavailable");
    return buf;
}

const char *display_text(char *buf, size_t len) {
    std::snprintf(buf, len, "480 x 480 AMOLED");
    return buf;
}

const char *ui_engine_text(char *buf, size_t len) {
    std::snprintf(buf, len, "LVGL %d.%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR);
    return buf;
}

void reset_ui_preferences() { app_reset_ui_preferences(); }

// ---- summaries (second line of each hub tile; ASCII only: the built-in fonts have no other glyphs) -------------

const char *display_summary(char *buf, size_t len) {
    if (night_get()) {
        std::snprintf(buf, len, "%ld%%, night %02ld-%02ld", static_cast<long>(brightness_get()),
                      static_cast<long>(night_start_get()), static_cast<long>(night_end_get()));
    } else {
        std::snprintf(buf, len, "%ld%%, night off", static_cast<long>(brightness_get()));
    }
    return buf;
}
const char *web_summary(char *buf, size_t len) {
    (void)buf;
    (void)len;
    return wifi_connected() ? "Session open" : "Use your phone";
}

// ---- tables ----------------------------------------------------------------------------------------------

#define FRAMINI_ROWS(rows) rows, static_cast<uint8_t>(sizeof(rows) / sizeof(rows[0]))

// What "fm_player" holds (app_preferences.cpp): play mode, sorting, display, colours, photo timing, transition, time zone.
void build_reset_scope(lv_obj_t *box) {
    add_text(box, "Display, playback, colours and time zone go back to defaults. Videos and Wi-Fi stay.", kTextMuted);
}

const HandeSettingsRow kVideoRows[] = {
    hande_row_info("Video source", video_source_text),
};
const HandeSettingsSection kVideoSections[] = {{nullptr, FRAMINI_ROWS(kVideoRows)}};
const HandeSettingsPage kVideoPage{"Videos", kVideoSections, 1};

const HandeSettingsRow kWebRows[] = {
    hande_row_info("Web Manager", web_status),
    hande_row_when(hande_row_action("Open Web Manager", start_manager), can_open),
    hande_row_when(hande_row_action("Start private hotspot", start_hotspot), can_open),
    hande_row_when(hande_row_action("Close Web Manager", stop_manager), can_close),
    hande_row_when(hande_row_custom("", build_web_qr), wifi_connected),
};
const HandeSettingsSection kWebSections[] = {{nullptr, FRAMINI_ROWS(kWebRows)}};
const HandeSettingsPage kWebPage{"Web upload", kWebSections, 1};
const HandeSettingsRow kNetworkRows[] = {
    hande_row_link("Web Manager", &kWebPage),
    hande_row_when(hande_row_action("Sync via Internet (NTP)", wifi_sync_internet_time),
                   []() -> bool { return wifi_web_mode() == WifiWebMode::LAN; }),
    hande_row_info("Setup", [](char *, size_t) -> const char * { return "Use hotspot"; }),
};
const HandeSettingsSection kNetworks{"NETWORKS", FRAMINI_ROWS(kNetworkRows)};

const HandeSettingsTile kTiles[] = {
    {LV_SYMBOL_VIDEO, "Videos", &kVideoPage, video_summary},
    {LV_SYMBOL_UPLOAD, "Web upload", &kWebPage, web_summary},
};

const HandeSettingsRow kBrightnessRows[] = {
    hande_row_slider("Brightness", 0, 100, brightness_get, brightness_set, percent_text),
};
const HandeSettingsRow kNightRows[] = {
    hande_row_toggle("Dim at night", night_get, night_set, "Lower brightness during the night hours"),
    hande_row_when(hande_row_stepper("Starts", 0, 23, 1, night_start_get, night_start_set, hour_text), night_get),
    hande_row_when(hande_row_stepper("Ends", 0, 23, 1, night_end_get, night_end_set, hour_text), night_get),
    hande_row_when(hande_row_slider("Night brightness", 0, 50, night_brightness_get, night_brightness_set,
                                    percent_text),
                   night_get),
};
const HandeSettingsRow kSleepRows[] = {
    hande_row_stepper("Screen off after", 0, kSleepCount - 1, 1, sleep_get, sleep_set, sleep_text),
};
const HandeSettingsSection kDisplaySections[] = {
    {nullptr, FRAMINI_ROWS(kBrightnessRows)},
    {HANDE_SETTINGS_NIGHT, FRAMINI_ROWS(kNightRows)},
    {HANDE_SETTINGS_SLEEP, FRAMINI_ROWS(kSleepRows)},
};
const HandeSettingsPage kDisplayPage{"Display", kDisplaySections, 3};

// Clears Framini's preferences (NVS "fm_player": app_preferences_reset()). Opens the shared "Reset Framini?"
// confirmation (the same as the System Menu's).
const HandeSettingsRow kAboutRows[] = {
    hande_row_info("Display", display_text),
    hande_row_info("UI engine", ui_engine_text),
    hande_row_custom("", build_reset_scope),
    hande_row_action("Reset Framini settings", reset_ui_preferences, nullptr, true),
};
const HandeSettingsSection kAboutExtra{"FRAMINI", FRAMINI_ROWS(kAboutRows)};
#undef FRAMINI_ROWS

}  // namespace

void framini_settings_open() {
    HandeSettingsConfig config{};
    config.app_name = "Framini";
    config.accent = ui_theme_accent();
    config.tiles = kTiles;
    config.tile_count = sizeof(kTiles) / sizeof(kTiles[0]);
    config.display = &kDisplayPage;
    config.display_summary = display_summary;
    config.about_extra = &kAboutExtra;
    config.wifi_connected = wifi_is_connected;
    config.wifi_ssid = wifi_get_ssid;
    config.wifi_rssi = wifi_get_rssi;
    config.wifi_ip = wifi_get_ip;
    config.wifi_state_text = network_status;
    config.wifi_extra = &kNetworks;
    // No on_open/on_close: app.cpp opens Settings only from the library, owns the touch feed while it is open and
    // notices the close itself (hande_settings_is_open()), outside LVGL's event handling.
    hande_settings_open(config);
}
