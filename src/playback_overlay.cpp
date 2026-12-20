#include "playback_overlay.h"
#include "app.h"
#include "hande_time.h"
#include "config.h"
#include "display_driver.h"
#include "overlay_font.h"
#include "cinema_title.h"
#include "touch_driver.h"
#include "touch_latch.h"
#include "ui_theme.h"
#include "wifi_manager.h"

#include <Arduino.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace {
struct Rect {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
};

constexpr int kControlsY = 413;
constexpr int kPrevX = 78;
constexpr int kPlayX = 193;
constexpr int kNextX = 304;
constexpr int kStopX = 412;
constexpr Rect kPrevRect{kPrevX - 48, kControlsY - 48, 96, 96};
constexpr Rect kPauseRect{kPlayX - 48, kControlsY - 48, 96, 96};
constexpr Rect kNextRect{kNextX - 48, kControlsY - 48, 96, 96};
constexpr Rect kStopRect{kStopX - 48, kControlsY - 48, 96, 96};
constexpr uint32_t kAutoHideMs = 3000U;
constexpr uint32_t kReleaseTimeoutMs = 1500U;
constexpr uint16_t kBlack = 0x0000;

struct FrameView {
    const uint16_t *pixels;
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
};

// Compose the frozen frame in aligned strips without a second framebuffer.
constexpr int kRows = 24;
static_assert(SCREEN_WIDTH == 480 && SCREEN_HEIGHT == 480, "480px control layout");
alignas(16) static uint16_t s_scratch[SCREEN_WIDTH * kRows];
bool s_overlay_touch_was_active = false;

bool contains(const Rect &rect, int16_t x, int16_t y) {
    return x >= rect.x && x < rect.x + rect.w &&
           y >= rect.y && y < rect.y + rect.h;
}

void copy_frame_region(const Rect &region, const FrameView &frame) {
    for (int y = 0; y < region.h; ++y) {
        const int sy = region.y + y;
        uint16_t *row = s_scratch + y * region.w;
        std::memset(row, 0, region.w * sizeof(*row));
        if (!frame.pixels || sy < frame.y || sy >= frame.y + frame.h) continue;

        // Fade only the frozen frame, leaving the middle of the image untouched.
        const int opacity = sy < 96 ? (96 - sy) * 2 : sy - 216;
        const unsigned light = 256 - std::min<int>(252, opacity);
        const int left = std::max<int>(0, frame.x);
        const int right = std::min<int>(region.w, frame.x + frame.w);
        for (int x = left; x < right; ++x) {
            const uint16_t pixel = __builtin_bswap16(
                frame.pixels[(sy - frame.y) * frame.w + (x - frame.x)]);
            const uint32_t r = ((pixel & 0xF800U) * light >> 8) & 0xF800U;
            const uint32_t g = ((pixel & 0x07E0U) * light >> 8) & 0x07E0U;
            const uint32_t b = (pixel & 0x001FU) * light >> 8;
            row[x] = __builtin_bswap16(r | g | b);
        }
    }
}

void blend_alpha_pixel(
    const Rect &region, int16_t x, int16_t y,
    uint8_t alpha, uint16_t color) {
    if (alpha == 0U || x < 0 || x >= region.w || y < 0 || y >= region.h) {
        return;
    }

    const std::size_t scratch_index =
        static_cast<std::size_t>(y) * region.w + x;
    const uint16_t frame_pixel =
        __builtin_bswap16(s_scratch[scratch_index]);
    const uint16_t frame_r = (frame_pixel >> 11) & 0x1FU;
    const uint16_t frame_g = (frame_pixel >> 5) & 0x3FU;
    const uint16_t frame_b = frame_pixel & 0x1FU;
    const uint16_t color_r = (color >> 11) & 0x1FU;
    const uint16_t color_g = (color >> 5) & 0x3FU;
    const uint16_t color_b = color & 0x1FU;
    const uint16_t inverse_alpha = 255U - alpha;
    const uint16_t out_r =
        frame_r * inverse_alpha / 255U + color_r * alpha / 255U;
    const uint16_t out_g =
        frame_g * inverse_alpha / 255U + color_g * alpha / 255U;
    const uint16_t out_b =
        frame_b * inverse_alpha / 255U + color_b * alpha / 255U;
    const uint16_t output =
        static_cast<uint16_t>((out_r << 11) | (out_g << 5) | out_b);
    s_scratch[scratch_index] = __builtin_bswap16(output);
}

const OverlayGlyph *find_overlay_glyph(uint16_t codepoint) {
    std::size_t low = 0;
    std::size_t high = kOverlayGlyphCount;
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2U;
        if (kOverlayGlyphs[middle].cp < codepoint) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    if (low >= kOverlayGlyphCount || kOverlayGlyphs[low].cp != codepoint) {
        return nullptr;
    }
    return &kOverlayGlyphs[low].g;
}

uint16_t next_codepoint(const char *&text) {
    const uint8_t first = static_cast<uint8_t>(*text++);
    if (first < 0x80U) return first;

    uint16_t codepoint;
    uint8_t continuation_count;
    if ((first & 0xE0U) == 0xC0U) {
        codepoint = first & 0x1FU;
        continuation_count = 1U;
    } else if ((first & 0xF0U) == 0xE0U) {
        codepoint = first & 0x0FU;
        continuation_count = 2U;
    } else {
        return 0xFFFFU;
    }

    for (uint8_t i = 0; i < continuation_count; ++i) {
        const uint8_t next = static_cast<uint8_t>(*text);
        if (next == 0U || (next & 0xC0U) != 0x80U) return 0xFFFFU;
        ++text;
        codepoint = static_cast<uint16_t>((codepoint << 6) | (next & 0x3FU));
    }
    return codepoint;
}

uint16_t overlay_text_width(const char *text) {
    uint16_t width = 0;
    const char *cursor = text == nullptr ? "" : text;
    while (*cursor != '\0') {
        const OverlayGlyph *glyph = find_overlay_glyph(next_codepoint(cursor));
        if (glyph != nullptr) width = static_cast<uint16_t>(width + glyph->advance);
    }
    return width;
}

void blend_text_alpha(
    const Rect &region, const char *text,
    int16_t pen_x, int16_t baseline_y, uint16_t color, int spacing = 0) {
    baseline_y -= region.y;
    const char *cursor = text == nullptr ? "" : text;
    while (*cursor != '\0') {
        const OverlayGlyph *glyph = find_overlay_glyph(next_codepoint(cursor));
        if (glyph == nullptr) continue;

        const int16_t glyph_x = pen_x + glyph->bearing_x;
        const int16_t glyph_y = baseline_y + glyph->top;
        for (int16_t gy = 0; gy < glyph->h; ++gy) {
            for (int16_t gx = 0; gx < glyph->w; ++gx) {
                const uint8_t alpha = kOverlayFontAtlas[
                    glyph->offset + static_cast<std::size_t>(gy) * glyph->w + gx];
                blend_alpha_pixel(
                    region, glyph_x + gx, glyph_y + gy, alpha, color);
            }
        }
        pen_x = static_cast<int16_t>(pen_x + glyph->advance + spacing);
    }
}

// Rounded rectangles and circles share one edge coverage calculation. Use
// doubled pixel centres so even-sized shapes stay symmetric about the target.
int coverage(int dx, int dy, int radius) {
    const int d2 = dx * dx + dy * dy;
    const int outer = 2 * radius + 1;
    const int delta = outer * outer - d2;
    if (delta <= 0) return 0;
    if (delta >= 8 * radius) return 255;
    return delta * 255 / (8 * radius);
}

void rounded_control(const Rect &region, int cx, int w, int h, int radius,
                     uint16_t color, bool outline = false) {
    const int start = std::max<int>(region.y, kControlsY - h / 2);
    const int end = std::min<int>(region.y + region.h, kControlsY + h / 2);
    for (int y = start; y < end; ++y) {
        const int dy = std::max<int>(0, std::abs(2 * (y - kControlsY) + 1) - h + 2 * radius);
        for (int x = cx - w / 2; x < cx + w / 2; ++x) {
            const int dx = std::max<int>(0, std::abs(2 * (x - cx) + 1) - w + 2 * radius);
            int alpha = coverage(dx, dy, radius);
            if (outline) alpha = (alpha - coverage(dx, dy, radius - 2)) * 3 / 8;
            blend_alpha_pixel(region, x, y - region.y, alpha, color);
        }
    }
}

void triangle(const Rect &region, int base, int direction, int w, int h, uint16_t color) {
    for (int y = -h / 2; y < h / 2; ++y) {
        const int row = kControlsY + y - region.y;
        if (row < 0 || row >= region.h) continue;
        const int extent = (h - std::abs(2 * y + 1)) * w * 255 / h;
        for (int i = 0; i * 255 < extent; ++i) {
            blend_alpha_pixel(region, base + direction * i, row,
                              std::min<int>(255, extent - i * 255), color);
        }
    }
}

void draw_controls(const Rect &region, uint16_t accent, uint16_t text) {
    rounded_control(region, kPrevX - 10, 4, 20, 2, text);
    triangle(region, kPrevX + 8, -1, 17, 20, text);
    rounded_control(region, kPlayX, 66, 66, 33, accent);
    triangle(region, kPlayX - 6, 1, 19, 22, kBlack);
    triangle(region, kNextX - 8, 1, 17, 20, text);
    rounded_control(region, kNextX + 10, 4, 20, 2, text);
    rounded_control(region, kStopX, 80, 58, 16, text, true);
    rounded_control(region, kStopX, 16, 16, 3, text);
}

void fit_series(char *output, std::size_t output_size, const char *name) {
    std::snprintf(output, output_size, "Series: %s", name);
    if (overlay_text_width(output) <= 300U) return;
    if (output_size < 4U) {
        output[0] = '\0';
        return;
    }

    std::size_t keep = std::strlen(output);
    if (keep > output_size - 4U) keep = output_size - 4U;
    while (keep > 0U) {
        --keep;
        while (keep > 0U &&
               (static_cast<uint8_t>(output[keep]) & 0xC0U) == 0x80U) {
            --keep;
        }
        output[keep] = '.';
        output[keep + 1U] = '.';
        output[keep + 2U] = '.';
        output[keep + 3U] = '\0';
        if (overlay_text_width(output) <= 300U) return;
    }
    output[0] = '\0';
}

void draw_overlay(
    const FrameView &frame, const char *filename,
    int position, int total, const char *series_name) {
    const uint16_t accent = ui_theme_accent_rgb565();
    const uint16_t text_primary = ui_theme_text_primary_rgb565();
    char series[96] = "FRAMINI";
    const bool named = series_name && *series_name;
    if (named) fit_series(series, sizeof(series), series_name);
    char clock[16] = {};
    struct tm local;
    if (hande_time_local(&local)) {
        std::snprintf(clock, sizeof(clock), "%02d:%02d", local.tm_hour, local.tm_min);
    }
    char count[24];
    std::snprintf(count, sizeof(count), "%02d / %02d", position, total);
    const int count_x = 456 - overlay_text_width(count);
    for (int16_t y = 0; y < SCREEN_HEIGHT; y += kRows) {
        if (y >= 96 && y < 216) continue;
        const Rect strip{0, y, SCREEN_WIDTH, kRows};
        copy_frame_region(strip, frame);
        if (y == 24 || y == 48) {
            blend_text_alpha(strip, series, 24, 46, text_primary, named ? 0 : 2);
            blend_text_alpha(strip, clock, 456 - overlay_text_width(clock), 47, text_primary);
        }
        if (y >= 288 && y < 360) {
            cinema_title(s_scratch, strip.w, strip.h, 24, 302 - y,
                         count_x - 40, filename, true);
            blend_text_alpha(strip, count, count_x, 338, accent);
        }
        if (y == 360) {
            for (int x = 24; x < 456; ++x) {
                blend_alpha_pixel(strip, x, 0, 45, text_primary);
                blend_alpha_pixel(strip, x, 1, 45, text_primary);
            }
        }
        if (y >= 360 && y < 456) draw_controls(strip, accent, text_primary);
        display_driver_push_be_rgb565(s_scratch, strip.x, strip.y, strip.w, strip.h);
    }
}

void wait_for_release() {
    TouchPoint current;
    const uint32_t started = millis();
    for (;;) {
        const bool valid = touch_driver_get_current_sample(current);
        const uint32_t elapsed =
            static_cast<uint32_t>(millis() - started);
        if (!valid || !current.active || elapsed >= kReleaseTimeoutMs) {
            touch_latch_sync(s_overlay_touch_was_active, valid && current.active);
            touch_driver_flush();
            return;
        }
        delay(5);
    }
}

void repaint_letterbox(
    int16_t video_x, int16_t video_y, int16_t video_w, int16_t video_h) {
    int16_t left = video_x;
    int16_t top = video_y;
    int16_t right = video_x + video_w;
    int16_t bottom = video_y + video_h;
    if (left < 0) left = 0;
    if (left > SCREEN_WIDTH) left = SCREEN_WIDTH;
    if (top < 0) top = 0;
    if (top > SCREEN_HEIGHT) top = SCREEN_HEIGHT;
    if (right < 0) right = 0;
    if (right > SCREEN_WIDTH) right = SCREEN_WIDTH;
    if (bottom < 0) bottom = 0;
    if (bottom > SCREEN_HEIGHT) bottom = SCREEN_HEIGHT;
    if (right < left) right = left;
    if (bottom < top) bottom = top;

    if (top > 0) {
        display_driver_fill_rect(0, 0, SCREEN_WIDTH, top, kBlack);
    }
    if (bottom < SCREEN_HEIGHT) {
        display_driver_fill_rect(
            0, bottom, SCREEN_WIDTH, SCREEN_HEIGHT - bottom, kBlack);
    }
    if (left > 0 && bottom > top) {
        display_driver_fill_rect(0, top, left, bottom - top, kBlack);
    }
    if (right < SCREEN_WIDTH && bottom > top) {
        display_driver_fill_rect(
            right, top, SCREEN_WIDTH - right, bottom - top, kBlack);
    }
}

PlaybackCommand finish(
    PlaybackCommand command, int16_t video_x, int16_t video_y,
    int16_t video_w, int16_t video_h) {
    wait_for_release();
    repaint_letterbox(video_x, video_y, video_w, video_h);
    return command;
}
}

PlaybackCommand playback_overlay_run(
    const uint16_t *frame,
    int16_t video_x, int16_t video_y, int16_t video_w, int16_t video_h,
    const char *filename, int position, int total, bool browse_mode,
    const char *series_name) {
    const FrameView frame_view{
        frame, video_x, video_y, video_w, video_h};
    draw_overlay(frame_view, filename, position, total, series_name);

    // The touch that opened the overlay is only a reveal gesture.
    wait_for_release();
    uint32_t last_touch_ms = millis();

    for (;;) {
        if (app_poll_system_menu()) {
            // System-menu rendering covers the entire screen. Restore both the
            // frozen video and its existing controls when the menu is cancelled.
            display_driver_clear(kBlack);
            if (frame != nullptr && video_w > 0 && video_h > 0) {
                display_driver_push_be_rgb565(frame, video_x, video_y, video_w, video_h);
            }
            draw_overlay(frame_view, filename, position, total, series_name);
            TouchPoint after_menu{};
            touch_latch_sync(s_overlay_touch_was_active,
                touch_driver_get_current_sample(after_menu) && after_menu.active);
            last_touch_ms = millis();
        }
        TouchPoint current;
        const bool valid = touch_driver_get_current_sample(current);
        const bool active = valid && current.active;
        const bool pressed =
            touch_latch_update(s_overlay_touch_was_active, active);

        if (active) last_touch_ms = millis();
        if (pressed) {
            if (contains(kPrevRect, current.x, current.y)) {
                return finish(
                    PlaybackCommand::PREV, video_x, video_y, video_w, video_h);
            }
            if (contains(kNextRect, current.x, current.y)) {
                return finish(
                    PlaybackCommand::NEXT, video_x, video_y, video_w, video_h);
            }
            if (contains(kPauseRect, current.x, current.y)) {
                return finish(
                    PlaybackCommand::NONE,
                    video_x, video_y, video_w, video_h);
            } else if (contains(kStopRect, current.x, current.y)) {
                return finish(
                    PlaybackCommand::STOP,
                    video_x, video_y, video_w, video_h);
            } else {
                return finish(
                    PlaybackCommand::NONE,
                    video_x, video_y, video_w, video_h);
            }
        }

        if (!browse_mode && millis() - last_touch_ms >= kAutoHideMs) {
            return finish(
                PlaybackCommand::NONE, video_x, video_y, video_w, video_h);
        }
        app_drain_settings_commands();
        delay(5);
    }
}
