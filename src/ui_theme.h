#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>

constexpr uint32_t UI_THEME_DEFAULT_ACCENT =
    UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].signature;

enum class ThemeRole : uint8_t {
    SIGNATURE,
    TEXT,
    DIM,
};

uint32_t ui_theme_sanitize_accent(uint32_t rgb);
void ui_theme_set_accent(uint32_t rgb);
void ui_theme_set_colors(uint32_t signature, uint32_t text, uint32_t text_dim);
void ui_theme_apply_palette(std::size_t index);
uint32_t ui_theme_accent();
std::size_t ui_theme_palette_index_for_accent(uint32_t rgb);
std::size_t ui_theme_palette_index_for_colors(
    uint32_t signature, uint32_t text, uint32_t text_dim);
uint32_t ui_theme_accent_from_stored_value(uint32_t stored);
uint32_t ui_theme_text_primary();
uint32_t ui_theme_text_secondary();
uint32_t ui_theme_text_disabled();
uint32_t ui_theme_selection_fill();
float ui_theme_contrast_against_black(uint32_t rgb);
float ui_theme_contrast_ratio(uint32_t first, uint32_t second);
uint16_t ui_theme_accent_rgb565();
uint16_t ui_theme_text_primary_rgb565();
uint16_t ui_theme_text_secondary_rgb565();
