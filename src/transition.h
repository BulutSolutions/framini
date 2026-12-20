#pragma once

#include <cstdint>

enum class TransitionEffect : uint8_t {
    CUT = 0,
    SLIDE = 1,
    VSLIDE = 2,
    CROSSFADE = 3,
    FADE_BLACK = 4,
    CIRCLE_WIPE = 5,
    CURTAIN = 6,
    RANDOM = 7,
};

constexpr TransitionEffect TRANSITION_EFFECT_DEFAULT = TransitionEffect::SLIDE;

const char *transition_effect_api_name(TransitionEffect effect);
TransitionEffect transition_effect_from_api_name(const char *name);

// Performs a non-blocking smooth visual transition between old_frame and new_frame.
// Both frames must be 480x480 RGB565 in big-endian format.
// forward_direction: true for Next/Auto-advance, false for Prev.
void transition_run(
    const uint16_t *old_frame, const uint16_t *new_frame,
    TransitionEffect effect, bool forward_direction);
