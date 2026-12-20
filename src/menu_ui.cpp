#include "menu_ui.h"

#include "config.h"
#include "display_driver.h"
#include "file_catalog.h"
#include "ui_fonts.h"
#include "ui_symbols.h"
#include "ui_theme.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace {
constexpr uint32_t kBackground = UI_COLOR_BLACK;
constexpr uint32_t kSurface = UI_COLOR_BLACK;
constexpr uint32_t kAutoAccent = 0x1000000;
uint32_t accent() {
    return ui_theme_accent();
}

uint32_t primary() {
    return ui_theme_text_primary();
}

uint32_t secondary() {
    return ui_theme_text_secondary();
}

lv_color_t color(uint32_t hex) {
    return lv_color_hex(hex);
}

bool in_rect(int16_t x, int16_t y, int16_t rx, int16_t ry,
             int16_t width, int16_t height) {
    return x >= rx && x < rx + width && y >= ry && y < ry + height;
}

void style_box(lv_obj_t *object, uint32_t background, int32_t radius,
               uint32_t border = kAutoAccent, int32_t border_width = 0) {
    if (border == kAutoAccent) border = accent();
    lv_obj_set_style_bg_color(object, color(background), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(object, radius, 0);
    lv_obj_set_style_border_width(object, border_width, 0);
    lv_obj_set_style_border_color(object, color(border), 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t *box(lv_obj_t *parent, int16_t x, int16_t y,
              int16_t width, int16_t height, uint32_t background,
              int32_t radius, uint32_t border = kAutoAccent,
              int32_t border_width = 0) {
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    style_box(object, background, radius, border, border_width);
    return object;
}

lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                uint32_t text_color) {
    lv_obj_t *object = lv_label_create(parent);
    lv_label_set_text(object, text);
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_text_color(object, color(text_color), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_TRANSP, 0);
    return object;
}

lv_obj_t *centered_label(lv_obj_t *parent, const char *text,
                         const lv_font_t *font, uint32_t text_color) {
    lv_obj_t *object = label(parent, text, font, text_color);
    lv_obj_center(object);
    return object;
}

lv_obj_t *prepare() {
    lv_obj_t *screen = display_driver_lvgl_screen();
    lv_obj_clean(screen);
    style_box(screen, kBackground, 0);
    return screen;
}

void render() {
    display_driver_lvgl_render();
}

void add_primary_button(lv_obj_t *screen, int16_t y, const char *text,
                        bool destructive = false) {
    lv_obj_t *button = box(
        screen, 24, y, 432, 60,
        destructive ? kSurface : accent(), 16,
        destructive ? kSurface : accent(), 0);
    centered_label(button, text, &lv_ui_16,
                   destructive ? UI_COLOR_ERROR : kBackground);
}

std::string display_name(const std::string &path) {
    const std::size_t slash = path.find_last_of('/');
    std::string result =
        slash == std::string::npos ? path : path.substr(slash + 1);
    const MediaType type = file_catalog_media_type(result);
    if (type == MediaType::VIDEO && result.size() > 4) {
        result.resize(result.size() - 4);
    } else if (type == MediaType::IMAGE && result.size() > 4) {
        std::string lower = result;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char value) {
                           return static_cast<char>(std::tolower(value));
                       });
        const bool jpeg = lower.size() >= 5 &&
            lower.compare(lower.size() - 5, 5, ".jpeg") == 0;
        result.resize(result.size() - (jpeg ? 5 : 4));
    }
    std::replace(result.begin(), result.end(), '_', ' ');
    return result;
}

}  // namespace

void menu_ui_show_boot(const char *status) {
    lv_obj_t *screen = prepare();
    lv_obj_t *glyph =
        label(screen, UI_SYM_PLAY, &lv_ui_icons_32, accent());
    lv_obj_align(glyph, LV_ALIGN_TOP_MID, 0, 160);
    lv_obj_t *title =
        label(screen, "FRAMINI", &lv_ui_24, primary());
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 226);
    lv_obj_t *eyebrow =
        label(screen, "SMART PHOTO & VIDEO FRAME", &lv_ui_14, secondary());
    lv_obj_align(eyebrow, LV_ALIGN_TOP_MID, 0, 260);
    if (status != nullptr && status[0] != '\0') {
        lv_obj_t *status_label =
            label(screen, status, &lv_ui_16, accent());
        lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 300);
    }
    render();
}

void menu_ui_show_now_playing(const std::string &path) {
    lv_obj_t *screen = prepare();
    lv_obj_t *glyph =
        label(screen, UI_SYM_PLAY, &lv_ui_icons_32, accent());
    lv_obj_align(glyph, LV_ALIGN_TOP_MID, 0, 156);
    lv_obj_t *eyebrow =
        label(screen, "NOW PLAYING", &lv_ui_14, secondary());
    lv_obj_align(eyebrow, LV_ALIGN_TOP_MID, 0, 224);
    const std::string name = display_name(path);
    lv_obj_t *filename =
        label(screen, name.c_str(), &lv_ui_20, primary());
    lv_obj_set_pos(filename, 32, 258);
    lv_obj_set_width(filename, 416);
    lv_obj_set_style_text_align(filename, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(filename, LV_LABEL_LONG_DOT);
    lv_obj_t *support =
        label(
            screen, "Tap anywhere to stop", &lv_ui_14,
            secondary());
    lv_obj_align(support, LV_ALIGN_TOP_MID, 0, 310);
    render();
}

void menu_ui_show_playback_error(const std::string &path, const char *reason) {
    lv_obj_t *screen = prepare();
    lv_obj_t *glyph =
        label(screen, UI_SYM_WARNING, &lv_ui_icons_32, UI_COLOR_ERROR);
    lv_obj_align(glyph, LV_ALIGN_TOP_MID, 0, 106);
    lv_obj_t *title =
        label(screen, "Couldn't play video", &lv_ui_24, primary());
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 180);
    const std::string name = display_name(path);
    lv_obj_t *filename =
        label(screen, name.c_str(), &lv_ui_20, primary());
    lv_obj_set_pos(filename, 40, 226);
    lv_obj_set_width(filename, 400);
    lv_obj_set_style_text_align(filename, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(filename, LV_LABEL_LONG_DOT);
    lv_obj_t *message = label(
        screen, reason == nullptr ? "The video could not be played" : reason,
        &lv_ui_16, secondary());
    lv_obj_align(message, LV_ALIGN_TOP_MID, 0, 270);
    add_primary_button(screen, 326, "Back to videos");
    render();
}

void menu_ui_show_video_upload(const char *filename, uint64_t received_bytes,
                               uint64_t total_bytes) {
    lv_obj_t *screen = prepare();
    lv_obj_t *glyph =
        label(screen, UI_SYM_REFRESH, &lv_ui_icons_32, accent());
    lv_obj_align(glyph, LV_ALIGN_TOP_MID, 0, 62);

    const MediaType media_type =
        filename != nullptr ? file_catalog_media_type(filename) : MediaType::UNSUPPORTED;
    const char *title_text =
        media_type == MediaType::IMAGE ? "Receiving image" :
        (media_type == MediaType::VIDEO ? "Receiving video" : "Receiving media");
    lv_obj_t *title =
        label(screen, title_text, &lv_ui_24, primary());
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 118);

    lv_obj_t *filename_label = label(
        screen, filename == nullptr ? "" : filename, &lv_ui_20, primary());
    lv_obj_set_pos(filename_label, 32, 164);
    lv_obj_set_width(filename_label, 416);
    lv_obj_set_style_text_align(filename_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(filename_label, LV_LABEL_LONG_DOT);

    uint32_t percent = 0;
    if (total_bytes > 0) {
        percent = static_cast<uint32_t>(
            std::min<uint64_t>(100, (received_bytes * 100) / total_bytes));
    }
    lv_obj_t *track = box(screen, 48, 218, 384, 18, kSurface, 9,
                          accent(), 2);
    const int16_t fill_width = static_cast<int16_t>(
        (static_cast<uint64_t>(percent) * 380U) / 100U);
    if (fill_width > 0) box(track, 2, 2, fill_width, 14, accent(), 7);

    char progress[80];
    if (total_bytes > 0) {
        std::snprintf(
            progress, sizeof(progress), "%llu / %llu bytes  (%lu%%)",
            static_cast<unsigned long long>(received_bytes),
            static_cast<unsigned long long>(total_bytes),
            static_cast<unsigned long>(percent));
    } else {
        std::snprintf(progress, sizeof(progress), "%llu bytes received",
                      static_cast<unsigned long long>(received_bytes));
    }
    lv_obj_t *progress_label = label(screen, progress, &lv_ui_16, secondary());
    lv_obj_align(progress_label, LV_ALIGN_TOP_MID, 0, 254);

    lv_obj_t *support = label(
        screen, "Playback is paused to protect the SD card.\n"
                "Dismissing does not cancel the upload.",
        &lv_ui_14, secondary());
    lv_obj_set_width(support, 432);
    lv_obj_set_style_text_align(support, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(support, LV_ALIGN_TOP_MID, 0, 292);
    add_primary_button(screen, 344, "Dismiss to library");
    render();
}

MenuHit menu_ui_hit_test(MenuPage page, int16_t x, int16_t y) {
    switch (page) {
        case MenuPage::PLAYBACK_ERROR:
            if (in_rect(x, y, 24, 326, 432, 60))
                return {MenuAction::RETURN_TO_LIBRARY, 0};
            break;
        case MenuPage::VIDEO_UPLOAD:
            if (in_rect(x, y, 24, 344, 432, 60))
                return {MenuAction::DISMISS_UPLOAD, 0};
            break;
    }
    return {MenuAction::NONE, 0};
}
