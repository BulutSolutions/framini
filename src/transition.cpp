#include "transition.h"
#include "config.h"
#include "display_driver.h"

#include <Arduino.h>
#include <cmath>
#include <cstring>
#include <esp_random.h>

namespace {
constexpr int16_t kScreenWidth = SCREEN_WIDTH;
constexpr int16_t kScreenHeight = SCREEN_HEIGHT;
constexpr int16_t kStripHeight = 16;
constexpr std::size_t kStripPixels = static_cast<std::size_t>(kScreenWidth) * kStripHeight;

static uint16_t s_strip[kStripPixels];

inline uint16_t blend565_be(uint16_t old_be, uint16_t new_be, uint32_t a) {
    const uint32_t ia = 32U - a;
    const uint16_t old_native = __builtin_bswap16(old_be);
    const uint16_t new_native = __builtin_bswap16(new_be);

    const uint32_t rb = (((old_native & 0xF81FU) * ia + (new_native & 0xF81FU) * a) >> 5U) & 0xF81FU;
    const uint32_t g  = (((old_native & 0x07E0U) * ia + (new_native & 0x07E0U) * a) >> 5U) & 0x07E0U;

    return __builtin_bswap16(static_cast<uint16_t>(rb | g));
}

inline uint16_t scale565_be(uint16_t pixel_be, uint32_t a) {
    const uint16_t native_val = __builtin_bswap16(pixel_be);
    const uint32_t rb = (((native_val & 0xF81FU) * a) >> 5U) & 0xF81FU;
    const uint32_t g  = (((native_val & 0x07E0U) * a) >> 5U) & 0x07E0U;

    return __builtin_bswap16(static_cast<uint16_t>(rb | g));
}

void run_slide(
    const uint16_t *old_frame, const uint16_t *new_frame, bool forward) {
    constexpr int kSteps = 10;
    for (int step = 1; step <= kSteps; ++step) {
        const int16_t offset = static_cast<int16_t>(
            (static_cast<int32_t>(kScreenWidth) * step) / kSteps);
        if (step == kSteps) break;

        for (int16_t strip_y = 0; strip_y < kScreenHeight; strip_y += kStripHeight) {
            const int16_t current_strip_h = min<int16_t>(kStripHeight, kScreenHeight - strip_y);
            for (int16_t row = 0; row < current_strip_h; ++row) {
                const int16_t y = strip_y + row;
                uint16_t *dest_row = &s_strip[static_cast<std::size_t>(row) * kScreenWidth];
                const uint16_t *old_row = &old_frame[static_cast<std::size_t>(y) * kScreenWidth];
                const uint16_t *new_row = &new_frame[static_cast<std::size_t>(y) * kScreenWidth];

                if (forward) {
                    const int16_t old_part_w = kScreenWidth - offset;
                    std::memcpy(dest_row, &old_row[offset], static_cast<std::size_t>(old_part_w) * sizeof(uint16_t));
                    std::memcpy(&dest_row[old_part_w], new_row, static_cast<std::size_t>(offset) * sizeof(uint16_t));
                } else {
                    const int16_t old_part_w = kScreenWidth - offset;
                    std::memcpy(dest_row, &new_row[old_part_w], static_cast<std::size_t>(offset) * sizeof(uint16_t));
                    std::memcpy(&dest_row[offset], old_row, static_cast<std::size_t>(old_part_w) * sizeof(uint16_t));
                }
            }
            display_driver_push_be_rgb565(s_strip, 0, strip_y, kScreenWidth, current_strip_h);
        }
        delay(12);
    }
}

void run_vslide(
    const uint16_t *old_frame, const uint16_t *new_frame, bool forward) {
    constexpr int kSteps = 10;
    for (int step = 1; step <= kSteps; ++step) {
        const int16_t offset = static_cast<int16_t>(
            (static_cast<int32_t>(kScreenHeight) * step) / kSteps);
        if (step == kSteps) break;

        for (int16_t strip_y = 0; strip_y < kScreenHeight; strip_y += kStripHeight) {
            const int16_t current_strip_h = min<int16_t>(kStripHeight, kScreenHeight - strip_y);
            for (int16_t row = 0; row < current_strip_h; ++row) {
                const int16_t y = strip_y + row;
                uint16_t *dest_row = &s_strip[static_cast<std::size_t>(row) * kScreenWidth];
                const uint16_t *src_row = nullptr;

                if (forward) {
                    // Next: slide up. Top (480 - offset) rows are old frame shifted up, bottom offset rows are new frame.
                    if (y < kScreenHeight - offset) {
                        src_row = &old_frame[static_cast<std::size_t>(y + offset) * kScreenWidth];
                    } else {
                        src_row = &new_frame[static_cast<std::size_t>(y - (kScreenHeight - offset)) * kScreenWidth];
                    }
                } else {
                    // Prev: slide down. Top offset rows are new frame, bottom (480 - offset) rows are old frame shifted down.
                    if (y < offset) {
                        src_row = &new_frame[static_cast<std::size_t>(y + (kScreenHeight - offset)) * kScreenWidth];
                    } else {
                        src_row = &old_frame[static_cast<std::size_t>(y - offset) * kScreenWidth];
                    }
                }
                std::memcpy(dest_row, src_row, static_cast<std::size_t>(kScreenWidth) * sizeof(uint16_t));
            }
            display_driver_push_be_rgb565(s_strip, 0, strip_y, kScreenWidth, current_strip_h);
        }
        delay(12);
    }
}

void run_crossfade(const uint16_t *old_frame, const uint16_t *new_frame) {
    constexpr int kSteps = 10;
    for (int step = 1; step <= kSteps; ++step) {
        if (step == kSteps) break;
        const uint32_t a = (static_cast<uint32_t>(step) * 32U) / kSteps;

        for (int16_t strip_y = 0; strip_y < kScreenHeight; strip_y += kStripHeight) {
            const int16_t current_strip_h = min<int16_t>(kStripHeight, kScreenHeight - strip_y);
            const std::size_t count = static_cast<std::size_t>(kScreenWidth) * current_strip_h;
            const std::size_t offset = static_cast<std::size_t>(strip_y) * kScreenWidth;
            const uint16_t *src_old = &old_frame[offset];
            const uint16_t *src_new = &new_frame[offset];

            for (std::size_t i = 0; i < count; ++i) {
                s_strip[i] = blend565_be(src_old[i], src_new[i], a);
            }
            display_driver_push_be_rgb565(s_strip, 0, strip_y, kScreenWidth, current_strip_h);
        }
        delay(15);
    }
}

void run_fade_black(const uint16_t *old_frame, const uint16_t *new_frame) {
    constexpr int kPhaseSteps = 5;
    for (int step = 1; step <= kPhaseSteps; ++step) {
        const uint32_t a = 32U - (static_cast<uint32_t>(step) * 32U) / kPhaseSteps;
        for (int16_t strip_y = 0; strip_y < kScreenHeight; strip_y += kStripHeight) {
            const int16_t current_strip_h = min<int16_t>(kStripHeight, kScreenHeight - strip_y);
            const std::size_t count = static_cast<std::size_t>(kScreenWidth) * current_strip_h;
            const std::size_t offset = static_cast<std::size_t>(strip_y) * kScreenWidth;
            const uint16_t *src = &old_frame[offset];

            for (std::size_t i = 0; i < count; ++i) {
                s_strip[i] = scale565_be(src[i], a);
            }
            display_driver_push_be_rgb565(s_strip, 0, strip_y, kScreenWidth, current_strip_h);
        }
        delay(12);
    }

    for (int step = 1; step <= kPhaseSteps; ++step) {
        if (step == kPhaseSteps) break;
        const uint32_t a = (static_cast<uint32_t>(step) * 32U) / kPhaseSteps;
        for (int16_t strip_y = 0; strip_y < kScreenHeight; strip_y += kStripHeight) {
            const int16_t current_strip_h = min<int16_t>(kStripHeight, kScreenHeight - strip_y);
            const std::size_t count = static_cast<std::size_t>(kScreenWidth) * current_strip_h;
            const std::size_t offset = static_cast<std::size_t>(strip_y) * kScreenWidth;
            const uint16_t *src = &new_frame[offset];

            for (std::size_t i = 0; i < count; ++i) {
                s_strip[i] = scale565_be(src[i], a);
            }
            display_driver_push_be_rgb565(s_strip, 0, strip_y, kScreenWidth, current_strip_h);
        }
        delay(12);
    }
}

void run_circle_wipe(const uint16_t *old_frame, const uint16_t *new_frame) {
    constexpr int kSteps = 12;
    constexpr int32_t kMaxRadius = 340; // sqrt(240^2 + 240^2)
    for (int step = 1; step <= kSteps; ++step) {
        if (step == kSteps) break;
        const int32_t r = (kMaxRadius * step) / kSteps;
        const int32_t r2 = r * r;

        for (int16_t strip_y = 0; strip_y < kScreenHeight; strip_y += kStripHeight) {
            const int16_t current_strip_h = min<int16_t>(kStripHeight, kScreenHeight - strip_y);
            for (int16_t row = 0; row < current_strip_h; ++row) {
                const int16_t y = strip_y + row;
                const int32_t dy = static_cast<int32_t>(y) - 240;
                const int32_t dy2 = dy * dy;
                uint16_t *dest_row = &s_strip[static_cast<std::size_t>(row) * kScreenWidth];
                const uint16_t *old_row = &old_frame[static_cast<std::size_t>(y) * kScreenWidth];
                const uint16_t *new_row = &new_frame[static_cast<std::size_t>(y) * kScreenWidth];

                if (dy2 >= r2) {
                    std::memcpy(dest_row, old_row, static_cast<std::size_t>(kScreenWidth) * sizeof(uint16_t));
                } else {
                    const int16_t dx = static_cast<int16_t>(std::sqrt(static_cast<float>(r2 - dy2)));
                    const int16_t x0 = max<int16_t>(0, 240 - dx);
                    const int16_t x1 = min<int16_t>(kScreenWidth, 240 + dx);
                    if (x0 > 0) {
                        std::memcpy(dest_row, old_row, static_cast<std::size_t>(x0) * sizeof(uint16_t));
                    }
                    if (x1 > x0) {
                        std::memcpy(&dest_row[x0], &new_row[x0], static_cast<std::size_t>(x1 - x0) * sizeof(uint16_t));
                    }
                    if (x1 < kScreenWidth) {
                        std::memcpy(&dest_row[x1], &old_row[x1], static_cast<std::size_t>(kScreenWidth - x1) * sizeof(uint16_t));
                    }
                }
            }
            display_driver_push_be_rgb565(s_strip, 0, strip_y, kScreenWidth, current_strip_h);
        }
        delay(14);
    }
}

void run_curtain(const uint16_t *old_frame, const uint16_t *new_frame) {
    constexpr int kSteps = 10;
    for (int step = 1; step <= kSteps; ++step) {
        if (step == kSteps) break;
        const int16_t half_open = static_cast<int16_t>(
            (static_cast<int32_t>(kScreenWidth / 2) * step) / kSteps);
        const int16_t x0 = (kScreenWidth / 2) - half_open;
        const int16_t x1 = (kScreenWidth / 2) + half_open;

        for (int16_t strip_y = 0; strip_y < kScreenHeight; strip_y += kStripHeight) {
            const int16_t current_strip_h = min<int16_t>(kStripHeight, kScreenHeight - strip_y);
            for (int16_t row = 0; row < current_strip_h; ++row) {
                const int16_t y = strip_y + row;
                uint16_t *dest_row = &s_strip[static_cast<std::size_t>(row) * kScreenWidth];
                const uint16_t *old_row = &old_frame[static_cast<std::size_t>(y) * kScreenWidth];
                const uint16_t *new_row = &new_frame[static_cast<std::size_t>(y) * kScreenWidth];

                if (x0 > 0) {
                    std::memcpy(dest_row, old_row, static_cast<std::size_t>(x0) * sizeof(uint16_t));
                }
                if (x1 > x0) {
                    std::memcpy(&dest_row[x0], &new_row[x0], static_cast<std::size_t>(x1 - x0) * sizeof(uint16_t));
                }
                if (x1 < kScreenWidth) {
                    std::memcpy(&dest_row[x1], &old_row[x1], static_cast<std::size_t>(kScreenWidth - x1) * sizeof(uint16_t));
                }
            }
            display_driver_push_be_rgb565(s_strip, 0, strip_y, kScreenWidth, current_strip_h);
        }
        delay(14);
    }
}
}

const char *transition_effect_api_name(TransitionEffect effect) {
    switch (effect) {
        case TransitionEffect::CUT: return "cut";
        case TransitionEffect::SLIDE: return "slide";
        case TransitionEffect::VSLIDE: return "vslide";
        case TransitionEffect::CROSSFADE: return "crossfade";
        case TransitionEffect::FADE_BLACK: return "fade_black";
        case TransitionEffect::CIRCLE_WIPE: return "circle_wipe";
        case TransitionEffect::CURTAIN: return "curtain";
        case TransitionEffect::RANDOM: return "random";
    }
    return "slide";
}

TransitionEffect transition_effect_from_api_name(const char *name) {
    if (name == nullptr) return TransitionEffect::SLIDE;
    if (std::strcmp(name, "cut") == 0) return TransitionEffect::CUT;
    if (std::strcmp(name, "slide") == 0) return TransitionEffect::SLIDE;
    if (std::strcmp(name, "vslide") == 0 || std::strcmp(name, "vertical") == 0) {
        return TransitionEffect::VSLIDE;
    }
    if (std::strcmp(name, "crossfade") == 0) return TransitionEffect::CROSSFADE;
    if (std::strcmp(name, "fade_black") == 0 || std::strcmp(name, "fade") == 0) {
        return TransitionEffect::FADE_BLACK;
    }
    if (std::strcmp(name, "circle_wipe") == 0 || std::strcmp(name, "circle") == 0 ||
        std::strcmp(name, "iris") == 0) {
        return TransitionEffect::CIRCLE_WIPE;
    }
    if (std::strcmp(name, "curtain") == 0 || std::strcmp(name, "shutter") == 0) {
        return TransitionEffect::CURTAIN;
    }
    if (std::strcmp(name, "random") == 0) return TransitionEffect::RANDOM;
    return TransitionEffect::SLIDE;
}

void transition_run(
    const uint16_t *old_frame, const uint16_t *new_frame,
    TransitionEffect effect, bool forward_direction) {
    if (new_frame == nullptr) return;
    if (old_frame == nullptr || effect == TransitionEffect::CUT) {
        display_driver_push_be_rgb565(new_frame, 0, 0, kScreenWidth, kScreenHeight);
        return;
    }

    if (effect == TransitionEffect::RANDOM) {
        static constexpr TransitionEffect kPool[] = {
            TransitionEffect::SLIDE,
            TransitionEffect::VSLIDE,
            TransitionEffect::CROSSFADE,
            TransitionEffect::FADE_BLACK,
            TransitionEffect::CIRCLE_WIPE,
            TransitionEffect::CURTAIN,
        };
        constexpr std::size_t kPoolSize = sizeof(kPool) / sizeof(kPool[0]);
        effect = kPool[esp_random() % kPoolSize];
    }

    switch (effect) {
        case TransitionEffect::SLIDE:
            run_slide(old_frame, new_frame, forward_direction);
            break;
        case TransitionEffect::VSLIDE:
            run_vslide(old_frame, new_frame, forward_direction);
            break;
        case TransitionEffect::CROSSFADE:
            run_crossfade(old_frame, new_frame);
            break;
        case TransitionEffect::FADE_BLACK:
            run_fade_black(old_frame, new_frame);
            break;
        case TransitionEffect::CIRCLE_WIPE:
            run_circle_wipe(old_frame, new_frame);
            break;
        case TransitionEffect::CURTAIN:
            run_curtain(old_frame, new_frame);
            break;
        case TransitionEffect::CUT:
        case TransitionEffect::RANDOM:
        default:
            break;
    }

    // Always push the clean, exact incoming frame as the final display state
    display_driver_push_be_rgb565(new_frame, 0, 0, kScreenWidth, kScreenHeight);
}
