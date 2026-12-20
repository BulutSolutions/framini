#include "browser_ui.h"
#include "app.h"
#include "battery_manager.h"
#include "config.h"
#include "display_driver.h"
#include "hande_settings.h"
#include "hande_time.h"
#include "ui_fonts.h"
#include "ui_symbols.h"
#include "ui_theme.h"

#include <algorithm>
#include "cinema_preview.h"
#include <Arduino.h>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace {
constexpr int16_t kHeaderButtonY = 14;
constexpr int16_t kHeaderButtonSize = 56;
constexpr int16_t kBatteryIndicatorX = 236;
constexpr int16_t kBatteryIndicatorWidth = 84;
constexpr int16_t kClockIndicatorX = 324;
constexpr int16_t kClockIndicatorWidth = 68;
lv_image_dsc_t s_background{};
lv_obj_t *s_play = nullptr;
lv_obj_t *s_clock_label = nullptr;
lv_obj_t *s_battery_percentage = nullptr;
lv_obj_t *s_battery_icon = nullptr;

lv_color_t color(uint32_t hex) {
    return lv_color_hex(hex);
}

void reset_object_cache() {
    s_play = nullptr;
    s_clock_label = nullptr;
    s_battery_percentage = nullptr;
    s_battery_icon = nullptr;
}

void style_box(lv_obj_t *object, uint32_t background, int32_t radius) {
    lv_obj_set_style_bg_color(object, color(background), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(object, radius, 0);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t *make_box(lv_obj_t *parent, int16_t x, int16_t y,
                   int16_t width, int16_t height, uint32_t background,
                   int32_t radius) {
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    style_box(object, background, radius);
    return object;
}

lv_obj_t *make_label(lv_obj_t *parent, const char *text,
                     const lv_font_t *font, uint32_t text_color) {
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color(text_color), 0);
    lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, 0);
    return label;
}

lv_obj_t *make_centered_label(lv_obj_t *parent, const char *text,
                              const lv_font_t *font,
                              uint32_t text_color) {
    lv_obj_t *label = make_label(parent, text, font, text_color);
    lv_obj_center(label);
    return label;
}

bool in_rect(int16_t x, int16_t y, int16_t rect_x, int16_t rect_y,
             int16_t width, int16_t height) {
    return x >= rect_x && x < rect_x + width &&
           y >= rect_y && y < rect_y + height;
}

// The shared Settings gear (top-right, 56 px + 16 px touch margin). LVGL only draws it here; the tap is
// hit-tested by hand (gear_hit) because Framini's LVGL has no input device outside Settings.
void add_settings_gear(lv_obj_t *screen) {
    hande_settings_gear_create(screen, nullptr);
}

// The gear's touch rectangle, cut off above the media list (UI_LIST_TOP) so it never takes a tap meant for the
// first row: 392..479 x 0..83 (the shared rectangle reaches y 87).
bool gear_hit(int16_t x, int16_t y) {
    lv_area_t area;
    hande_settings_gear_area(&area);
    if (area.y2 >= UI_LIST_TOP) area.y2 = UI_LIST_TOP - 1;
    return x >= area.x1 && x <= area.x2 && y >= area.y1 && y <= area.y2;
}

lv_obj_t *prepare_screen() {
    lv_obj_t *screen = display_driver_lvgl_screen();
    lv_obj_clean(screen);
    reset_object_cache();
    style_box(screen, UI_COLOR_BLACK, 0);
    return screen;
}

void add_battery_indicator(lv_obj_t *screen) {
    const int8_t percent = battery_manager_get_percent();
    if (!battery_manager_is_ready() ||
        !battery_manager_is_present() || percent < 0) {
        return;
    }

    const bool charging = battery_manager_is_charging();
    const bool low = percent <= 15 && !charging;
    const char *symbol = charging
        ? UI_SYM_BATTERY_CHARGING
        : (low ? UI_SYM_BATTERY_ALERT : UI_SYM_BATTERY);

    lv_obj_t *indicator = make_box(
        screen, kBatteryIndicatorX, kHeaderButtonY,
        kBatteryIndicatorWidth, kHeaderButtonSize,
        UI_COLOR_BLACK, 0);
    lv_obj_set_style_bg_opa(indicator, LV_OPA_TRANSP, 0);
    s_battery_icon = make_label(
        indicator, symbol, &lv_ui_24,
        low ? UI_COLOR_ERROR : (charging ? ui_theme_accent() : ui_theme_text_primary()));
    lv_obj_set_pos(s_battery_icon, 0, 15);  // 24 px glyph, 20 px text: one readable status line

    char percent_text[8];
    std::snprintf(percent_text, sizeof(percent_text), "%d%%",
                  static_cast<int>(percent));
    s_battery_percentage = make_label(
        indicator, percent_text, &lv_ui_20,
        low ? UI_COLOR_ERROR : ui_theme_text_primary());
    lv_obj_set_pos(s_battery_percentage, 28, 17);
}

void add_clock_indicator(lv_obj_t *screen) {
    s_clock_label = nullptr;
    char time_buf[16];
    struct tm local;
    if (hande_time_local(&local)) {
        std::snprintf(time_buf, sizeof(time_buf), "%02d:%02d", local.tm_hour, local.tm_min);
    } else {
        std::snprintf(time_buf, sizeof(time_buf), "--:--");
    }

    lv_obj_t *indicator = make_box(
        screen, kClockIndicatorX, kHeaderButtonY,
        kClockIndicatorWidth, kHeaderButtonSize,
        UI_COLOR_BLACK, 0);
    lv_obj_set_style_bg_opa(indicator, LV_OPA_TRANSP, 0);
    s_clock_label = make_label(
        indicator, time_buf, &lv_ui_20,
        ui_theme_text_primary());
    lv_obj_set_pos(s_clock_label, 0, 17);
}

enum class StateKind { EMPTY, SD_ERROR, CATALOG_ERROR };

void draw_state(StateKind kind) {
    lv_obj_t *screen = prepare_screen();
    const bool is_error = kind != StateKind::EMPTY;
    const char *title = "No media yet";
    const char *support = "Add AVI or JPEG files to /videos";
    const char *action = "Refresh";
    if (kind == StateKind::SD_ERROR) {
        title = "SD card unavailable";
        support = "Check the card, then try again";
        action = "Try again";
    } else if (kind == StateKind::CATALOG_ERROR) {
        title = "Media couldn't be loaded";
        support = "Check that /videos exists on the card";
    }

    add_settings_gear(screen);

    lv_obj_t *icon = make_label(
        screen, is_error ? UI_SYM_WARNING : UI_SYM_PLAY,
        &lv_ui_24, is_error ? UI_COLOR_ERROR : ui_theme_accent());
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 132);

    lv_obj_t *title_label =
        make_label(screen, title, &lv_ui_24, ui_theme_text_primary());
    lv_obj_align(title_label, LV_ALIGN_TOP_MID, 0, 194);

    lv_obj_t *support_label =
        make_label(
            screen, support, &lv_ui_16, ui_theme_text_primary());
    lv_obj_align(support_label, LV_ALIGN_TOP_MID, 0, 246);

    // The SD error screen can stay up for hours: no solid accent block there
    // (AMOLED standard R3), an outlined button instead (accent border + text).
    const bool outlined = kind == StateKind::SD_ERROR;
    lv_obj_t *button = make_box(
        screen, UI_PRIMARY_BUTTON_X, UI_PRIMARY_BUTTON_Y,
        UI_PRIMARY_BUTTON_WIDTH, UI_PRIMARY_BUTTON_HEIGHT,
        outlined ? UI_COLOR_BLACK : ui_theme_accent(),
        UI_PRIMARY_BUTTON_RADIUS);
    if (outlined) {
        lv_obj_set_style_border_width(button, 1, 0);
        lv_obj_set_style_border_color(button, color(ui_theme_accent()), 0);
    }
    make_centered_label(button, action, &lv_ui_16,
                        outlined ? ui_theme_accent() : UI_COLOR_BLACK);
    if (kind == StateKind::EMPTY) {
        lv_obj_t *secondary =
            make_box(screen, 120, 394, 240, 56, UI_COLOR_BLACK, 16);
        make_centered_label(
            secondary, "Open settings", &lv_ui_16,
            ui_theme_accent());
    }
    display_driver_lvgl_render();
}
}

void BrowserUi::showCatalog(const FileCatalog &catalog) {
    if (catalog.empty()) {
        resetScroll();
        draw_state(StateKind::EMPTY);
        return;
    }

    lv_obj_t *screen = prepare_screen();
    const int total = static_cast<int>(catalog.size());
    selected_index_ = std::max(0, std::min(selected_index_, total - 1));
    first_ = std::max(0, std::min(first_, total - cinema::kVisible));
    if (selected_index_ < first_) first_ = selected_index_;
    if (selected_index_ >= first_ + cinema::kVisible) first_ = selected_index_ - cinema::kVisible + 1;
    const auto *pixels = cinema::compose(catalog, first_, selected_index_);
    if (pixels) {
        auto &d = s_background;
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_RGB565;
        d.header.w = SCREEN_WIDTH;
        d.header.h = SCREEN_HEIGHT;
        d.header.stride = SCREEN_WIDTH * 2;
        d.data_size = SCREEN_WIDTH * SCREEN_HEIGHT * 2;
        d.data = reinterpret_cast<const uint8_t *>(pixels);
        auto *image = lv_image_create(screen);
        lv_image_set_src(image, &d);
        lv_obj_set_pos(image, 0, 0);
    } else {
        const char *p = catalog.at(selected_index_).c_str();
        const char *slash = std::strrchr(p, '/');
        auto *name = make_label(screen, slash ? slash + 1 : p, &lv_ui_24, ui_theme_text_primary());
        lv_obj_set_pos(name, 24, 274);
        lv_obj_set_width(name, 340);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    }

    const auto &playlist = catalog.activePlaylistName();
    const bool all = playlist.empty() || playlist == "all";
    auto *title = make_label(screen, all ? "FRAMINI" : playlist.c_str(),
                             &lv_font_montserrat_20, ui_theme_text_primary());
    lv_obj_set_style_text_letter_space(title, all ? 3 : 0, 0);
    lv_obj_set_pos(title, 24, 30);
    lv_obj_set_width(title, 206);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    add_battery_indicator(screen);
    add_clock_indicator(screen);
    add_settings_gear(screen);
    char count[32];
    std::snprintf(count, sizeof(count), "%02d    /    %02d", selected_index_ + 1, total);
    lv_obj_set_pos(make_label(screen, count, &lv_ui_20, ui_theme_accent()), 25, 233);
    s_play = make_box(screen, 384, 252, 66, 66, ui_theme_accent(), 33);
    make_centered_label(s_play, UI_SYM_PLAY, &lv_ui_icons_32, UI_COLOR_BLACK);

    for (int i = 0; i < cinema::kVisible && i+first_ < total; ++i) {
        const int x = 20 + i * cinema::kPitch;
        if (i + first_ == selected_index_) {
            auto *ring = make_box(screen, x-5, 363, 90, 90, 0, 15);
            lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(ring, 3, 0);
            lv_obj_set_style_border_color(ring, color(ui_theme_accent()), 0);
        }
        if (!pixels || catalog.typeAt(first_ + i) == MediaType::VIDEO) {
            auto *badge = make_box(screen, x+24, 392, 32, 32, 0x101419, 16);
            lv_obj_set_style_bg_opa(badge, LV_OPA_70, 0);
            make_centered_label(badge, catalog.typeAt(first_+i) == MediaType::VIDEO ?
                                UI_SYM_PLAY : UI_SYM_FILE, &lv_ui_20, ui_theme_text_primary());
        }
    }
    display_driver_lvgl_render();
}

void BrowserUi::select(const FileCatalog &catalog, int index) {
    if (catalog.empty()) return;
    const int next = std::max(0, std::min(index, static_cast<int>(catalog.size())-1));
    if (selected_index_ == next) return;
    selected_index_ = next;
    showCatalog(catalog);
}

void BrowserUi::showFilePressed(const FileCatalog &catalog, std::size_t index) {
    if (index >= catalog.size() || !s_play) return;
    lv_obj_set_style_bg_color(s_play, color(ui_theme_text_primary()), 0);
    display_driver_lvgl_render();
}

void BrowserUi::showMountError() {
    draw_state(StateKind::SD_ERROR);
}

void BrowserUi::showCatalogError() {
    draw_state(StateKind::CATALOG_ERROR);
}

BrowserHit BrowserUi::hitTest(int16_t x, int16_t y,
                              const FileCatalog &catalog) const {
    if (gear_hit(x, y)) {
        return {BrowserAction::OPEN_SETTINGS, 0};
    }
    if (catalog.empty()) {
        if (primaryActionHit(x, y)) return {BrowserAction::REFRESH, 0};
        if (in_rect(x, y, 120, 394, 240, 56)) {
            return {BrowserAction::OPEN_SETTINGS, 0};
        }
        return {BrowserAction::NONE, 0};
    }
    if (y >= cinema::kStripTop && x >= 14 && x < 469) {
        const auto i = static_cast<std::size_t>(first_ + (x - 14) / cinema::kPitch);
        if (i < catalog.size()) return {BrowserAction::PREVIEW, i};
    } else if (y >= UI_LIST_TOP && y < cinema::kStripTop && selected_index_ >= 0 &&
               static_cast<std::size_t>(selected_index_) < catalog.size()) {
        return {BrowserAction::SELECT_FILE, static_cast<std::size_t>(selected_index_)};
    }
    return {BrowserAction::NONE, 0};
}

bool BrowserUi::primaryActionHit(int16_t x, int16_t y) const {
    return in_rect(x, y, UI_PRIMARY_BUTTON_X, UI_PRIMARY_BUTTON_Y,
                   UI_PRIMARY_BUTTON_WIDTH, UI_PRIMARY_BUTTON_HEIGHT);
}

void BrowserUi::resetScroll() {
    selected_index_ = first_ = 0;
    cinema::invalidate();
}

void BrowserUi::updateClock() {
    if (s_clock_label == nullptr) return;
    struct tm local;
    if (!hande_time_local(&local)) return;
    char time_buf[16];
    std::snprintf(time_buf, sizeof(time_buf), "%02d:%02d", local.tm_hour, local.tm_min);
    lv_label_set_text(s_clock_label, time_buf);
}

void BrowserUi::updateBattery() {
    if (s_battery_percentage == nullptr || s_battery_icon == nullptr) return;
    const int8_t percent_val = battery_manager_get_percent();
    const uint8_t percent = percent_val >= 0 ? static_cast<uint8_t>(percent_val) : 100;
    const bool charging = battery_manager_is_charging();
    const bool low = percent <= 15 && !charging;
    char percent_text[8];
    std::snprintf(percent_text, sizeof(percent_text), "%d%%",
                  static_cast<int>(percent));
    lv_label_set_text(s_battery_percentage, percent_text);
    const char *symbol = charging
        ? UI_SYM_BATTERY_CHARGING
        : (low ? UI_SYM_BATTERY_ALERT : UI_SYM_BATTERY);
    lv_label_set_text(s_battery_icon, symbol);
    lv_obj_set_style_text_color(s_battery_icon, color(low ? UI_COLOR_ERROR : (charging ? ui_theme_accent() : ui_theme_text_primary())), 0);
    lv_obj_set_style_text_color(s_battery_percentage,
                                color(low ? UI_COLOR_ERROR : ui_theme_text_primary()), 0);
}

