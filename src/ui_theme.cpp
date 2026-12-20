#include "ui_theme.h"

#include <cmath>

namespace {
uint32_t s_signature = UI_THEME_DEFAULT_ACCENT;
uint32_t s_text = UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].text;
uint32_t s_text_dim = UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].text_dim;

double linear_channel(uint8_t channel) {
    const double value = static_cast<double>(channel) / 255.0;
    return value <= 0.04045
        ? value / 12.92
        : std::pow((value + 0.055) / 1.055, 2.4);
}

double luminance(uint32_t rgb) {
    return
        0.2126 * linear_channel(static_cast<uint8_t>(rgb >> 16)) +
        0.7152 * linear_channel(static_cast<uint8_t>(rgb >> 8)) +
        0.0722 * linear_channel(static_cast<uint8_t>(rgb));
}

uint8_t darken_channel(uint8_t channel) {
    return static_cast<uint8_t>(
        (static_cast<uint16_t>(channel) * 55U + 50U) / 100U);
}

uint8_t selection_channel(uint8_t channel) {
    // Twelve percent of the accent over true black.
    return static_cast<uint8_t>(
        (static_cast<uint16_t>(channel) * 12U + 50U) / 100U);
}
}

uint32_t ui_theme_sanitize_accent(uint32_t rgb) {
    if (rgb == 0 || rgb > 0xFFFFFF) return UI_THEME_DEFAULT_ACCENT;
    return rgb;
}

void ui_theme_set_accent(uint32_t rgb) {
    const std::size_t index = ui_theme_palette_index_for_accent(rgb);
    ui_theme_apply_palette(index);
}

void ui_theme_set_colors(uint32_t signature, uint32_t text,
                         uint32_t text_dim) {
    s_signature = signature;
    s_text = text;
    s_text_dim = text_dim;
}

void ui_theme_apply_palette(std::size_t index) {
    if (index >= UI_THEME_PALETTE_COUNT) index = UI_THEME_DEFAULT_INDEX;
    const UiThemePalette &palette = UI_THEME_PALETTES[index];
    ui_theme_set_colors(palette.signature, palette.text, palette.text_dim);
}

uint32_t ui_theme_accent() {
    return s_signature;
}

std::size_t ui_theme_palette_index_for_accent(uint32_t rgb) {
    for (std::size_t index = 0; index < UI_THEME_PALETTE_COUNT; ++index) {
        if (UI_THEME_PALETTES[index].signature == rgb) return index;
    }
    return UI_THEME_DEFAULT_INDEX;
}

std::size_t ui_theme_palette_index_for_colors(
    uint32_t signature, uint32_t text, uint32_t text_dim) {
    for (std::size_t index = 0; index < UI_THEME_PALETTE_COUNT; ++index) {
        const UiThemePalette &palette = UI_THEME_PALETTES[index];
        if (palette.signature == signature &&
            palette.text == text &&
            palette.text_dim == text_dim) {
            return index;
        }
    }
    return UI_THEME_PALETTE_COUNT;
}

uint32_t ui_theme_accent_from_stored_value(uint32_t stored) {
    if (stored < UI_THEME_PALETTE_COUNT) {
        return UI_THEME_PALETTES[stored].signature;
    }
    for (const UiThemePalette &palette : UI_THEME_PALETTES) {
        if (palette.signature == stored) return palette.signature;
    }
    return UI_THEME_DEFAULT_ACCENT;
}

uint32_t ui_theme_text_primary() {
    return s_text;
}

uint32_t ui_theme_text_secondary() {
    return s_text_dim;
}

uint32_t ui_theme_text_disabled() {
    const uint32_t text_dim = ui_theme_text_secondary();
    // Disabled text is not a fifth palette colour: reduce text_dim's RGB
    // channels by 45% toward black to preserve the palette's muted hue.
    return
        (static_cast<uint32_t>(
             darken_channel(static_cast<uint8_t>(text_dim >> 16))) << 16) |
        (static_cast<uint32_t>(
             darken_channel(static_cast<uint8_t>(text_dim >> 8))) << 8) |
        static_cast<uint32_t>(
            darken_channel(static_cast<uint8_t>(text_dim)));
}

uint32_t ui_theme_selection_fill() {
    const uint32_t accent = ui_theme_accent();
    return
        (static_cast<uint32_t>(
             selection_channel(static_cast<uint8_t>(accent >> 16))) << 16) |
        (static_cast<uint32_t>(
             selection_channel(static_cast<uint8_t>(accent >> 8))) << 8) |
        static_cast<uint32_t>(
            selection_channel(static_cast<uint8_t>(accent)));
}

float ui_theme_contrast_against_black(uint32_t rgb) {
    if (rgb > 0xFFFFFF) return 1.0F;
    return static_cast<float>((luminance(rgb) + 0.05) / 0.05);
}

float ui_theme_contrast_ratio(uint32_t first, uint32_t second) {
    if (first > 0xFFFFFF || second > 0xFFFFFF) return 1.0F;
    const double first_luminance = luminance(first);
    const double second_luminance = luminance(second);
    const double lighter = std::fmax(first_luminance, second_luminance);
    const double darker = std::fmin(first_luminance, second_luminance);
    return static_cast<float>((lighter + 0.05) / (darker + 0.05));
}

uint16_t ui_theme_accent_rgb565() {
    return ui_color_rgb565(ui_theme_accent());
}

uint16_t ui_theme_text_primary_rgb565() {
    return ui_color_rgb565(ui_theme_text_primary());
}

uint16_t ui_theme_text_secondary_rgb565() {
    return ui_color_rgb565(ui_theme_text_secondary());
}
