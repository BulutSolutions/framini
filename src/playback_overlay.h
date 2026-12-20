#pragma once

#include "video_player.h"

#include <cstdint>

PlaybackCommand playback_overlay_run(
    const uint16_t *frame,
    int16_t video_x, int16_t video_y, int16_t video_w, int16_t video_h,
    const char *filename, int position, int total, bool browse_mode,
    const char *series_name = nullptr);
