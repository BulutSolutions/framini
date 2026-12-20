#include <unity.h>

#include "ui_theme.h"

#include <cmath>

namespace {
struct Hsv {
    double hue;
    double saturation;
};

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

Hsv rgb_to_hsv(uint32_t rgb) {
    const double red = static_cast<double>((rgb >> 16) & 0xFFU) / 255.0;
    const double green = static_cast<double>((rgb >> 8) & 0xFFU) / 255.0;
    const double blue = static_cast<double>(rgb & 0xFFU) / 255.0;
    const double maximum = std::fmax(red, std::fmax(green, blue));
    const double minimum = std::fmin(red, std::fmin(green, blue));
    const double range = maximum - minimum;

    double hue = 0.0;
    if (range > 0.0) {
        if (maximum == red) {
            hue = 60.0 * std::fmod((green - blue) / range, 6.0);
        } else if (maximum == green) {
            hue = 60.0 * (((blue - red) / range) + 2.0);
        } else {
            hue = 60.0 * (((red - green) / range) + 4.0);
        }
        if (hue < 0.0) hue += 360.0;
    }
    return {hue, maximum == 0.0 ? 0.0 : range / maximum};
}

double hue_distance(double first, double second) {
    const double direct = std::fabs(first - second);
    return std::fmin(direct, 360.0 - direct);
}

void assert_not_error_like(uint32_t rgb) {
    const Hsv color = rgb_to_hsv(rgb);
    if (color.saturation > 0.35) {
        const Hsv error = rgb_to_hsv(UI_COLOR_ERROR);
        TEST_ASSERT_GREATER_OR_EQUAL_FLOAT(
            28.0F,
            static_cast<float>(hue_distance(color.hue, error.hue)));
    }
}
}

void test_invalid_accent_uses_default() {
    TEST_ASSERT_EQUAL_HEX32(
        UI_THEME_DEFAULT_ACCENT, ui_theme_sanitize_accent(0));
    TEST_ASSERT_EQUAL_HEX32(
        UI_THEME_DEFAULT_ACCENT, ui_theme_sanitize_accent(0x1000000));
}

void test_valid_accent_is_preserved_exactly() {
    TEST_ASSERT_EQUAL_HEX32(
        UI_COLOR_ERROR, ui_theme_sanitize_accent(UI_COLOR_ERROR));
    TEST_ASSERT_EQUAL_HEX32(0x0000FF, ui_theme_sanitize_accent(0x0000FF));
    TEST_ASSERT_EQUAL_HEX32(0x123456, ui_theme_sanitize_accent(0x123456));
}

void test_palettes_keep_exact_specified_values_and_names() {
    constexpr UiThemePalette expected[] = {
        {0xFF2BD1, 0xFFD6F6, 0x3D7F87, "Neon"},
        {0xFF6EC7, 0xFFD6EF, 0x3A8176, "Vapor"},
        {0x00E5FF, 0xD6FAFF, 0xB3509E, "Circuit"},
        {0x00FF9C, 0xD6FFEF, 0x6D7D38, "Matrix"},
        {0x7CFF00, 0xEAFFD6, 0x3D7F87, "Toxic"},
        {0xC6FF00, 0xF5FFD6, 0x9859C7, "Voltage"},
        {0xB14BFF, 0xEDD6FF, 0x3A8176, "Plasma"},
        {0xFFC400, 0xFFF5D6, 0xB3509E, "Blaze"},
        {0x00A2FF, 0xD6F0FF, 0xB65290, "Deep"},
    };
    TEST_ASSERT_EQUAL_size_t(
        sizeof(expected) / sizeof(expected[0]), UI_THEME_PALETTE_COUNT);
    TEST_ASSERT_EQUAL_size_t(0, UI_THEME_DEFAULT_INDEX);
    for (std::size_t index = 0; index < UI_THEME_PALETTE_COUNT; ++index) {
        TEST_ASSERT_EQUAL_HEX32(
            expected[index].signature,
            UI_THEME_PALETTES[index].signature);
        TEST_ASSERT_EQUAL_HEX32(
            expected[index].text, UI_THEME_PALETTES[index].text);
        TEST_ASSERT_EQUAL_HEX32(
            expected[index].text_dim, UI_THEME_PALETTES[index].text_dim);
        TEST_ASSERT_EQUAL_STRING(
            expected[index].name, UI_THEME_PALETTES[index].name);
    }
    TEST_ASSERT_EQUAL_HEX32(
        UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].signature,
        UI_COLOR_DEFAULT_ACCENT);
    TEST_ASSERT_EQUAL_HEX32(UI_COLOR_DEFAULT_ACCENT, UI_THEME_DEFAULT_ACCENT);
}

void test_every_palette_meets_contrast_hierarchy_and_error_hue_rules() {
    for (const UiThemePalette &palette : UI_THEME_PALETTES) {
        TEST_ASSERT_GREATER_OR_EQUAL(
            4.5F, ui_theme_contrast_against_black(palette.signature));
        TEST_ASSERT_GREATER_OR_EQUAL(
            4.5F, ui_theme_contrast_against_black(palette.text));
        TEST_ASSERT_GREATER_OR_EQUAL(
            4.5F, ui_theme_contrast_against_black(palette.text_dim));
        TEST_ASSERT_GREATER_OR_EQUAL_FLOAT(
            3.0F,
            static_cast<float>(
                (luminance(palette.text) + 0.05) /
                (luminance(palette.text_dim) + 0.05)));

        assert_not_error_like(palette.signature);
        assert_not_error_like(palette.text);
        assert_not_error_like(palette.text_dim);
    }
}

void test_custom_colors_are_independent_live_values() {
    const uint32_t signature = 0x12AB34;
    const uint32_t text = 0xDDEEFF;
    const uint32_t dim = 0x567890;
    ui_theme_set_colors(
        signature, text, dim);
    TEST_ASSERT_EQUAL_HEX32(signature, ui_theme_accent());
    TEST_ASSERT_EQUAL_HEX32(text, ui_theme_text_primary());
    TEST_ASSERT_EQUAL_HEX32(dim, ui_theme_text_secondary());
    TEST_ASSERT_EQUAL_size_t(
        UI_THEME_PALETTE_COUNT,
        ui_theme_palette_index_for_colors(
            ui_theme_accent(), ui_theme_text_primary(),
            ui_theme_text_secondary()));
}

void test_palette_accessors_return_explicit_colors() {
    for (const UiThemePalette &palette : UI_THEME_PALETTES) {
        ui_theme_set_accent(palette.signature);
        TEST_ASSERT_EQUAL_HEX32(palette.signature, ui_theme_accent());
        TEST_ASSERT_EQUAL_HEX32(palette.text, ui_theme_text_primary());
        TEST_ASSERT_EQUAL_HEX32(
            palette.text_dim, ui_theme_text_secondary());
        TEST_ASSERT_EQUAL_HEX16(
            ui_color_rgb565(palette.signature), ui_theme_accent_rgb565());
        TEST_ASSERT_EQUAL_HEX16(
            ui_color_rgb565(palette.text), ui_theme_text_primary_rgb565());
        TEST_ASSERT_EQUAL_HEX16(
            ui_color_rgb565(palette.text_dim),
            ui_theme_text_secondary_rgb565());
    }
}

void test_disabled_text_is_text_dim_darkened_by_45_percent() {
    ui_theme_set_accent(UI_THEME_PALETTES[0].signature);
    TEST_ASSERT_EQUAL_HEX32(0x22464A, ui_theme_text_disabled());
}

void test_selection_fill_is_twelve_percent_accent_over_black() {
    ui_theme_set_accent(UI_THEME_PALETTES[0].signature);
    TEST_ASSERT_EQUAL_HEX32(0x1F0519, ui_theme_selection_fill());
    ui_theme_set_accent(UI_THEME_PALETTES[8].signature);
    TEST_ASSERT_EQUAL_HEX32(0x00131F, ui_theme_selection_fill());
}

void test_stored_indices_and_exact_signatures_resolve() {
    for (std::size_t index = 0; index < UI_THEME_PALETTE_COUNT; ++index) {
        TEST_ASSERT_EQUAL_HEX32(
            UI_THEME_PALETTES[index].signature,
            ui_theme_accent_from_stored_value(
                static_cast<uint32_t>(index)));
        TEST_ASSERT_EQUAL_HEX32(
            UI_THEME_PALETTES[index].signature,
            ui_theme_accent_from_stored_value(
                UI_THEME_PALETTES[index].signature));
        TEST_ASSERT_EQUAL_size_t(
            index,
            ui_theme_palette_index_for_accent(
                UI_THEME_PALETTES[index].signature));
    }
    TEST_ASSERT_EQUAL_HEX32(
        UI_THEME_DEFAULT_ACCENT,
        ui_theme_accent_from_stored_value(0xEDB200));
    TEST_ASSERT_EQUAL_size_t(
        UI_THEME_DEFAULT_INDEX,
        ui_theme_palette_index_for_accent(0xEDB200));
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_invalid_accent_uses_default);
    RUN_TEST(test_valid_accent_is_preserved_exactly);
    RUN_TEST(test_palettes_keep_exact_specified_values_and_names);
    RUN_TEST(test_every_palette_meets_contrast_hierarchy_and_error_hue_rules);
    RUN_TEST(test_custom_colors_are_independent_live_values);
    RUN_TEST(test_palette_accessors_return_explicit_colors);
    RUN_TEST(test_disabled_text_is_text_dim_darkened_by_45_percent);
    RUN_TEST(test_selection_fill_is_twelve_percent_accent_over_black);
    RUN_TEST(test_stored_indices_and_exact_signatures_resolve);
    return UNITY_END();
}
