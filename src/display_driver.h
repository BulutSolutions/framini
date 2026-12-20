#pragma once

#include <cstdint>
#include <lvgl.h>

enum class DisplayFont : uint8_t {
    TITLE,
    FILENAME,
    CONTROL,
    SUPPORT,
    METADATA
};

bool display_driver_init();
void display_driver_set_brightness_percent(uint8_t percent);
lv_obj_t *display_driver_lvgl_screen();
void display_driver_lvgl_update();
void display_driver_lvgl_render();
void display_driver_clear(uint16_t color);
void display_driver_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
void display_driver_fill_rounded_rect(int16_t x, int16_t y, int16_t w, int16_t h,
                                     int16_t radius, uint16_t color);
void display_driver_fill_circle(int16_t x, int16_t y, int16_t radius, uint16_t color);
void display_driver_draw_circle(int16_t x, int16_t y, int16_t radius, uint16_t color);
void display_driver_draw_line(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                              uint16_t color);
void display_driver_draw_text(int16_t x, int16_t y, const char *text,
                              uint16_t color, DisplayFont font);
uint16_t display_driver_text_width(const char *text, DisplayFont font);
void display_driver_draw_text_centered(int16_t x, int16_t y, int16_t w, int16_t h,
                                      const char *text, uint16_t color,
                                      DisplayFont font);
void display_driver_draw_warning_glyph(int16_t center_x, int16_t center_y,
                                       int16_t size, uint16_t color);
void display_driver_push_be_rgb565(const uint16_t *pixels, int16_t x, int16_t y,
                                   int16_t width, int16_t height);
