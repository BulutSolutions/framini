#include "display_driver.h"
#include "config.h"

#include "hande_display.h"

#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <cstring>

// Framini's display names over the shared display driver (src/hande_display.cpp):
// 480x480, two 40-line strips in PSRAM, synchronous flush, auto-rotation (core hande_orientation, app.cpp).
// LVGL is render-only here; video, transitions, the playback overlay and the boot-error screen write to the
// panel directly through core's push/fill, which take upright coordinates and rotate for a turned UI. Arduino_GFX
// draws in panel coordinates, so while the UI is turned its shapes and text go through push/fill instead.

namespace {
lv_obj_t *s_lv_screen = nullptr;
uint8_t s_brightness_percent = 255U;

constexpr uint16_t kLvglBufferLines = 20;
constexpr int16_t kTextCanvasRows = 48;  // the tallest text: the 6x8 font at size 4 (32 px) plus margin

// Holds the shared panel lock for Arduino_GFX calls made directly from here.
class PanelLock {
public:
    PanelLock() { hande_display_panel_lock(); }
    ~PanelLock() { hande_display_panel_unlock(); }
    PanelLock(const PanelLock &) = delete;
    PanelLock &operator=(const PanelLock &) = delete;
};

uint8_t text_size_for(DisplayFont font) {
    switch (font) {
        case DisplayFont::TITLE: return 4;
        case DisplayFont::FILENAME:
        case DisplayFont::CONTROL: return 3;
        case DisplayFont::SUPPORT:
        case DisplayFont::METADATA: return 2;
    }
    return 2;
}

void select_font(Arduino_GFX *gfx, DisplayFont font) {
    // Only Arduino_GFX's built-in 6x8 font renders on this CO5300/QSPI panel,
    // and on-device testing requires it to be scaled to at least 2x.
    gfx->setFont(nullptr);
    gfx->setTextSize(text_size_for(font));
}

// Turned UI: the text is drawn into a canvas in memory and its lit pixels are sent as runs through core's fill
// (which rotates them); the panel under the text stays as it was, like Arduino_GFX's transparent text.
Arduino_Canvas *text_canvas() {
    static Arduino_Canvas *canvas = nullptr;
    if (canvas == nullptr) {
        canvas = new Arduino_Canvas(SCREEN_WIDTH, kTextCanvasRows, nullptr);
        if (!canvas->begin(GFX_SKIP_OUTPUT_BEGIN)) {
            delete canvas;
            canvas = nullptr;
        }
    }
    return canvas;
}

// Draws text whose top-left glyph pixel is at (x, y), in upright coordinates.
void draw_text_runs(int16_t x, int16_t y, const char *text, uint16_t color, DisplayFont font) {
    Arduino_Canvas *canvas = text_canvas();
    if (canvas == nullptr) return;
    canvas->fillScreen(0x0000);
    canvas->setTextWrap(false);
    select_font(canvas, font);
    canvas->setTextColor(0xFFFF);
    int16_t bounds_x = 0;
    int16_t bounds_y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    canvas->getTextBounds(text, 0, 0, &bounds_x, &bounds_y, &width, &height);
    canvas->setCursor(-bounds_x, -bounds_y);
    canvas->print(text);
    const uint16_t *pixels = canvas->getFramebuffer();
    const int16_t rows = static_cast<int16_t>(height < kTextCanvasRows ? height : kTextCanvasRows);
    const int16_t cols = static_cast<int16_t>(width < SCREEN_WIDTH ? width : SCREEN_WIDTH);
    for (int16_t row = 0; row < rows; ++row) {
        const uint16_t *line = pixels + row * SCREEN_WIDTH;
        int16_t col = 0;
        while (col < cols) {
            if (!line[col]) {
                ++col;
                continue;
            }
            const int16_t start = col;
            while (col < cols && line[col]) ++col;
            hande_display_fill_rect(x + start, y + row, col - start, 1, color);
        }
    }
}

// Turned UI: a rounded rectangle as one middle block plus one span per corner row (core's fill rotates them).
void fill_rounded_rect_spans(int16_t x, int16_t y, int16_t w, int16_t h, int16_t radius, uint16_t color) {
    int16_t r = radius;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0) r = 0;
    if (h > 2 * r) hande_display_fill_rect(x, y + r, w, h - 2 * r, color);
    const int32_t r2 = static_cast<int32_t>(r) * r;
    for (int16_t i = 0; i < r; ++i) {
        const int32_t dy = r - i;
        int16_t extent = r;
        while (extent > 0 && static_cast<int32_t>(extent) * extent + dy * dy > r2) --extent;
        const int16_t inset = r - extent;
        hande_display_fill_rect(x + inset, y + i, w - 2 * inset, 1, color);
        hande_display_fill_rect(x + inset, y + h - 1 - i, w - 2 * inset, 1, color);
    }
}
}

bool display_driver_init() {
    HandeDisplayConfig config;
    config.size = SCREEN_WIDTH;
    config.buffer_lines = kLvglBufferLines;
    config.double_buffer = true;
    config.buffers_in_psram = true;
    config.software_rotation = true;  // auto-rotation (app.cpp, core hande_orientation)
    config.render_mode = LV_DISPLAY_RENDER_MODE_PARTIAL;
    if (!hande_display_init(config)) return false;

    s_lv_screen = lv_obj_create(nullptr);
    lv_obj_remove_flag(s_lv_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_lv_screen, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_lv_screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_lv_screen, 0, 0);
    lv_obj_set_style_pad_all(s_lv_screen, 0, 0);
    lv_screen_load(s_lv_screen);
    return true;
}

void display_driver_set_brightness_percent(uint8_t percent) {
    if (hande_display_gfx() == nullptr) return;
    if (percent > 100) percent = 100;
    if (percent == s_brightness_percent) return;
    const uint8_t level =
        static_cast<uint8_t>((static_cast<uint16_t>(percent) * 255U) / 100U);
    hande_display_set_brightness(level);
    s_brightness_percent = percent;
}

lv_obj_t *display_driver_lvgl_screen() {
    return s_lv_screen;
}

void display_driver_lvgl_update() {
    if (hande_display_get() != nullptr) lv_timer_handler();
}

void display_driver_lvgl_render() {
    lv_display_t *display = hande_display_get();
    if (display != nullptr) {
        lv_obj_invalidate(s_lv_screen);
        lv_refr_now(display);
    }
}

void display_driver_clear(uint16_t color) {
    if (hande_display_rotated()) {
        hande_display_fill_rect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, color);
        return;
    }
    Arduino_GFX *gfx = hande_display_gfx();
    if (gfx == nullptr) return;
    PanelLock lock;
    gfx->fillScreen(color);
}

void display_driver_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    hande_display_fill_rect(x, y, w, h, color);
}

void display_driver_fill_rounded_rect(int16_t x, int16_t y, int16_t w, int16_t h,
                                     int16_t radius, uint16_t color) {
    if (hande_display_rotated()) {
        fill_rounded_rect_spans(x, y, w, h, radius, color);
        return;
    }
    Arduino_GFX *gfx = hande_display_gfx();
    if (gfx == nullptr) return;
    PanelLock lock;
    gfx->fillRoundRect(x, y, w, h, radius, color);
}

void display_driver_fill_circle(int16_t x, int16_t y, int16_t radius, uint16_t color) {
    if (radius < 0) return;
    const int32_t radius_squared = static_cast<int32_t>(radius) * radius;
    for (int16_t dy = -radius; dy <= radius; ++dy) {
        int16_t extent = radius;
        while (extent > 0 &&
               static_cast<int32_t>(extent) * extent +
                       static_cast<int32_t>(dy) * dy >
                   radius_squared) {
            --extent;
        }
        display_driver_fill_rect(
            x - extent, y + dy, extent * 2 + 1, 1, color);
    }
}

void display_driver_draw_circle(int16_t x, int16_t y, int16_t radius, uint16_t color) {
    if (radius < 0) return;
    const int32_t radius_squared = static_cast<int32_t>(radius) * radius;
    for (int16_t dy = -radius; dy <= radius; ++dy) {
        int16_t extent = radius;
        while (extent > 0 &&
               static_cast<int32_t>(extent) * extent +
                       static_cast<int32_t>(dy) * dy >
                   radius_squared) {
            --extent;
        }
        display_driver_fill_rect(x - extent, y + dy, 2, 1, color);
        display_driver_fill_rect(x + extent - 1, y + dy, 2, 1, color);
    }
}

void display_driver_draw_line(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                              uint16_t color) {
    const int16_t dx = abs(x1 - x0);
    const int16_t step_x = x0 < x1 ? 1 : -1;
    const int16_t dy = -abs(y1 - y0);
    const int16_t step_y = y0 < y1 ? 1 : -1;
    int16_t error = dx + dy;
    for (;;) {
        display_driver_fill_rect(x0, y0, 2, 2, color);
        if (x0 == x1 && y0 == y1) break;
        const int16_t doubled_error = error * 2;
        if (doubled_error >= dy) {
            error += dy;
            x0 += step_x;
        }
        if (doubled_error <= dx) {
            error += dx;
            y0 += step_y;
        }
    }
}

void display_driver_draw_text(int16_t x, int16_t y, const char *text,
                              uint16_t color, DisplayFont font) {
    if (text == nullptr) return;
    if (hande_display_rotated()) {
        draw_text_runs(x, y, text, color, font);
        return;
    }
    Arduino_GFX *gfx = hande_display_gfx();
    if (gfx == nullptr) return;
    PanelLock lock;
    gfx->setTextWrap(false);
    select_font(gfx, font);
    gfx->setTextColor(color);
    int16_t bounds_x = 0;
    int16_t bounds_y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    gfx->getTextBounds(text, 0, 0, &bounds_x, &bounds_y, &width, &height);
    gfx->setCursor(x - bounds_x, y - bounds_y);
    gfx->print(text);
}

uint16_t display_driver_text_width(const char *text, DisplayFont font) {
    if (text == nullptr) return 0;
    return static_cast<uint16_t>(
        std::strlen(text) * 6U * text_size_for(font));
}

void display_driver_draw_text_centered(int16_t x, int16_t y, int16_t w, int16_t h,
                                      const char *text, uint16_t color,
                                      DisplayFont font) {
    if (text == nullptr) return;
    if (hande_display_rotated()) {
        Arduino_Canvas *canvas = text_canvas();
        if (canvas == nullptr) return;
        select_font(canvas, font);
        int16_t bx = 0, by = 0;
        uint16_t tw = 0, th = 0;
        canvas->getTextBounds(text, 0, 0, &bx, &by, &tw, &th);
        draw_text_runs(x + (w - static_cast<int16_t>(tw)) / 2, y + (h - static_cast<int16_t>(th)) / 2, text, color,
                       font);
        return;
    }
    Arduino_GFX *gfx = hande_display_gfx();
    if (gfx == nullptr) return;
    PanelLock lock;
    gfx->setTextWrap(false);
    select_font(gfx, font);
    gfx->setTextColor(color);
    int16_t bounds_x = 0;
    int16_t bounds_y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    gfx->getTextBounds(text, 0, 0, &bounds_x, &bounds_y, &width, &height);
    const int16_t cursor_x =
        x + (w - static_cast<int16_t>(width)) / 2 - bounds_x;
    const int16_t cursor_y =
        y + (h - static_cast<int16_t>(height)) / 2 - bounds_y;
    gfx->setCursor(cursor_x, cursor_y);
    gfx->print(text);
}

void display_driver_draw_warning_glyph(int16_t center_x, int16_t center_y,
                                       int16_t size, uint16_t color) {
    const int16_t half = size / 2;
    const int16_t top_y = center_y - half;
    const int16_t bottom_y = center_y + half;
    const int16_t denominator = size > 0 ? size : 1;
    for (int16_t row = 0; row <= size; ++row) {
        const int16_t extent = static_cast<int16_t>(
            (static_cast<int32_t>(half) * row) / denominator);
        display_driver_fill_rect(
            center_x - extent, top_y + row, 3, 1, color);
        display_driver_fill_rect(
            center_x + extent - 2, top_y + row, 3, 1, color);
    }
    display_driver_fill_rect(center_x - half, bottom_y - 2, size + 1, 3, color);
    display_driver_fill_rect(center_x - 2, center_y - half / 3, 4, half, color);
    display_driver_fill_rect(center_x - 2, center_y + half / 2, 4, 4, color);
}

void display_driver_push_be_rgb565(const uint16_t *pixels, int16_t x, int16_t y,
                                   int16_t width, int16_t height) {
    if (pixels == nullptr) return;
    hande_display_push_be(x, y, width, height, pixels);
}
