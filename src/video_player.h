#pragma once

#include <cstdint>

#include "file_catalog.h"
#include "transition.h"

enum class PlaybackResult {
    STOPPED,
    NEXT_REQUESTED,
    PREV_REQUESTED,
    END_OF_FILE,
    OPEN_FAILED,
    OUT_OF_MEMORY,
    FRAME_TOO_LARGE,
    DECODE_FAILED,
    UNSUPPORTED_FRAME,
    IO_ERROR
};

enum class PlaybackCommand {
    NONE,
    STOP,
    NEXT,
    PREV
};

using PlaybackControlPoll = PlaybackCommand (*)(
    bool allow_overlay, const uint16_t *frame,
    int16_t video_x, int16_t video_y, int16_t video_w, int16_t video_h);

class VideoPlayer {
public:
    PlaybackResult play(const char *path, MediaType media_type,
                        uint8_t image_duration_seconds,
                        TransitionEffect transition_effect,
                        bool forward_direction,
                        PlaybackControlPoll control_poll);

    void reset_hold_frame();
};

const char *playback_result_message(PlaybackResult result);
