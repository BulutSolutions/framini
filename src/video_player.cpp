#include "video_player.h"
#include "config.h"
#include "display_driver.h"
#include "mjpeg_reader.h"
#include "sd_mutex.h"
#include "wifi_manager.h"

#include <Arduino.h>
#include <ESP32_JPEG_Library.h>
#include <SD.h>
#include <esp_heap_caps.h>
#include <cstdlib>
#include <cstring>

namespace {
struct AlignedBuffer {
    uint8_t *raw = nullptr;
    uint8_t *aligned = nullptr;
    std::size_t allocated_size = 0;

    bool allocate(std::size_t size) {
        if (raw != nullptr && allocated_size >= size) {
            return true;
        }
        if (raw != nullptr) {
            heap_caps_free(raw);
            raw = nullptr;
            aligned = nullptr;
            allocated_size = 0;
        }
        raw = static_cast<uint8_t *>(heap_caps_malloc(
            size + 15, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (raw == nullptr) return false;
        allocated_size = size;
        aligned = reinterpret_cast<uint8_t *>(
            (reinterpret_cast<uintptr_t>(raw) + 15U) & ~uintptr_t(15U));
        return true;
    }

    void release() {
        if (raw != nullptr) {
            heap_caps_free(raw);
            raw = nullptr;
            aligned = nullptr;
            allocated_size = 0;
        }
    }

    ~AlignedBuffer() {
        release();
    }
};

struct Metrics {
    uint64_t read_us = 0;
    uint64_t decode_us = 0;
    uint64_t push_us = 0;
    uint32_t reads = 0;
    uint32_t shown = 0;
    uint32_t skipped = 0;
};

PlaybackCommand poll_control(
    Metrics &metrics, PlaybackControlPoll poll, bool allow_overlay,
    const uint16_t *frame,
    int16_t video_x, int16_t video_y, int16_t video_w, int16_t video_h) {
    if (poll == nullptr) return PlaybackCommand::NONE;
    return poll(
        allow_overlay, frame, video_x, video_y, video_w, video_h);
}

PlaybackResult command_result(PlaybackCommand command) {
    switch (command) {
        case PlaybackCommand::STOP: return PlaybackResult::STOPPED;
        case PlaybackCommand::NEXT: return PlaybackResult::NEXT_REQUESTED;
        case PlaybackCommand::PREV: return PlaybackResult::PREV_REQUESTED;
        case PlaybackCommand::NONE: break;
    }
    return PlaybackResult::END_OF_FILE;
}

void log_metrics(const Metrics &m) {
    if (m.shown == 0 || m.reads == 0) return;
    Serial.printf("[video] shown=%lu skipped=%lu avg read=%llu us decode=%llu us push=%llu us\n",
                  static_cast<unsigned long>(m.shown),
                  static_cast<unsigned long>(m.skipped),
                  m.read_us / m.reads, m.decode_us / m.shown, m.push_us / m.shown);

}

PlaybackResult decode_jpeg(
    const uint8_t *jpeg, std::size_t jpeg_size, uint8_t *output,
    Metrics &metrics, int16_t &video_x, int16_t &video_y,
    int16_t &video_w, int16_t &video_h) {
    const uint32_t decode_start = micros();
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_RAW_TYPE_RGB565_BE;
    jpeg_dec_handle_t *decoder = jpeg_dec_open(&config);
    if (decoder == nullptr) return PlaybackResult::DECODE_FAILED;

    jpeg_dec_io_t io = {};
    jpeg_dec_header_info_t header = {};
    io.inbuf = const_cast<unsigned char *>(jpeg);
    io.inbuf_len = static_cast<int>(jpeg_size);
    jpeg_error_t error = jpeg_dec_parse_header(decoder, &io, &header);
    if (error != JPEG_ERR_OK || header.width <= 0 || header.height <= 0 ||
        header.width > SCREEN_WIDTH || header.height > SCREEN_HEIGHT) {
        jpeg_dec_close(decoder);
        return error == JPEG_ERR_OK
            ? PlaybackResult::UNSUPPORTED_FRAME
            : PlaybackResult::DECODE_FAILED;
    }
    const int consumed = io.inbuf_len - io.inbuf_remain;
    io.inbuf = const_cast<unsigned char *>(jpeg) + consumed;
    io.inbuf_len = io.inbuf_remain;
    io.outbuf = output;
    error = jpeg_dec_process(decoder, &io);
    jpeg_dec_close(decoder);
    metrics.decode_us += static_cast<uint32_t>(micros() - decode_start);
    if (error != JPEG_ERR_OK) return PlaybackResult::DECODE_FAILED;

    const int16_t offset_x = (SCREEN_WIDTH - header.width) / 2;
    const int16_t offset_y = (SCREEN_HEIGHT - header.height) / 2;

    if (header.width < SCREEN_WIDTH || header.height < SCREEN_HEIGHT) {
        uint16_t *pixels = reinterpret_cast<uint16_t *>(output);
        const int src_w = header.width;
        const int src_h = header.height;
        for (int r = src_h - 1; r >= 0; --r) {
            const uint16_t *src_row = &pixels[r * src_w];
            uint16_t *dst_row = &pixels[(offset_y + r) * SCREEN_WIDTH + offset_x];
            std::memmove(dst_row, src_row, src_w * sizeof(uint16_t));
            if (offset_x > 0) {
                std::memset(&pixels[(offset_y + r) * SCREEN_WIDTH], 0, offset_x * sizeof(uint16_t));
            }
            const int right_pad = SCREEN_WIDTH - (offset_x + src_w);
            if (right_pad > 0) {
                std::memset(&pixels[(offset_y + r) * SCREEN_WIDTH + offset_x + src_w], 0, right_pad * sizeof(uint16_t));
            }
        }
        if (offset_y > 0) {
            std::memset(pixels, 0, static_cast<std::size_t>(offset_y) * SCREEN_WIDTH * sizeof(uint16_t));
        }
        const int bottom_pad = SCREEN_HEIGHT - (offset_y + src_h);
        if (bottom_pad > 0) {
            std::memset(&pixels[(offset_y + src_h) * SCREEN_WIDTH], 0, static_cast<std::size_t>(bottom_pad) * SCREEN_WIDTH * sizeof(uint16_t));
        }
    }

    video_x = 0;
    video_y = 0;
    video_w = SCREEN_WIDTH;
    video_h = SCREEN_HEIGHT;
    return PlaybackResult::END_OF_FILE;
}

static AlignedBuffer s_hold_frame;
static bool s_has_hold_frame = false;
}

void VideoPlayer::reset_hold_frame() {
    s_has_hold_frame = false;
    s_hold_frame.release();
}

PlaybackResult VideoPlayer::play(
    const char *path, MediaType media_type, uint8_t image_duration_seconds,
    TransitionEffect transition_effect, bool forward_direction,
    PlaybackControlPoll control_poll) {
    if (!sd_mutex_lock(1000)) {
        Serial.println("[video] SD lock timeout opening media");
        return PlaybackResult::IO_ERROR;
    }
    File file = SD.open(path, FILE_READ);
    if (!file) {
        sd_mutex_unlock();
        return PlaybackResult::OPEN_FAILED;
    }

    AlignedBuffer frame;
    AlignedBuffer output;
    if (!frame.allocate(MJPEG_MAX_FRAME_SIZE) ||
        !output.allocate(MJPEG_OUTPUT_BUFFER_SIZE)) {
        file.close();
        sd_mutex_unlock();
        return PlaybackResult::OUT_OF_MEMORY;
    }

    Metrics metrics;
    int16_t video_x = 0;
    int16_t video_y = 0;
    int16_t video_w = SCREEN_WIDTH;
    int16_t video_h = SCREEN_HEIGHT;

    if (media_type == MediaType::IMAGE) {
        const std::size_t file_size = static_cast<std::size_t>(file.size());
        if (file_size == 0 || file_size > MJPEG_MAX_FRAME_SIZE) {
            file.close();
            sd_mutex_unlock();
            return file_size > MJPEG_MAX_FRAME_SIZE
                ? PlaybackResult::FRAME_TOO_LARGE
                : PlaybackResult::IO_ERROR;
        }
        std::size_t total_read = 0;
        while (total_read < file_size) {
            const std::size_t bytes_read = file.read(
                frame.aligned + total_read, file_size - total_read);
            if (bytes_read == 0) {
                file.close();
                sd_mutex_unlock();
                return PlaybackResult::IO_ERROR;
            }
            total_read += bytes_read;
            const PlaybackCommand command = poll_control(
                metrics, control_poll, false, nullptr,
                video_x, video_y, video_w, video_h);
            if (command != PlaybackCommand::NONE) {
                file.close();
                sd_mutex_unlock();
                return command_result(command);
            }
        }
        PlaybackResult result = decode_jpeg(
            frame.aligned, file_size, output.aligned, metrics,
            video_x, video_y, video_w, video_h);
        file.close();
        sd_mutex_unlock();
        if (result != PlaybackResult::END_OF_FILE) return result;
        if (s_has_hold_frame && transition_effect != TransitionEffect::CUT) {
            transition_run(
                reinterpret_cast<const uint16_t *>(s_hold_frame.aligned),
                reinterpret_cast<const uint16_t *>(output.aligned),
                transition_effect, forward_direction);
        } else {
            const uint32_t push_start = micros();
            display_driver_push_be_rgb565(
                reinterpret_cast<uint16_t *>(output.aligned),
                video_x, video_y, video_w, video_h);
            metrics.push_us += static_cast<uint32_t>(micros() - push_start);
        }
        ++metrics.shown;

        uint32_t remaining_ms =
            static_cast<uint32_t>(image_duration_seconds) * 1000U;
        uint32_t last_poll_ms = millis();
        while (remaining_ms > 0) {
            const uint32_t poll_started_ms = millis();
            const PlaybackCommand command = poll_control(
                metrics, control_poll, true,
                reinterpret_cast<const uint16_t *>(output.aligned),
                video_x, video_y, video_w, video_h);
            const uint32_t poll_finished_ms = millis();
            // playback_overlay_run() can own the screen for seconds. Treat
            // that interval as paused, like the existing AVI playback loop.
            const uint32_t active_elapsed_ms = poll_started_ms - last_poll_ms;
            remaining_ms = active_elapsed_ms >= remaining_ms
                ? 0U
                : remaining_ms - active_elapsed_ms;
            last_poll_ms = poll_finished_ms;
            if (command != PlaybackCommand::NONE) {
                if (command != PlaybackCommand::STOP && s_hold_frame.allocate(MJPEG_OUTPUT_BUFFER_SIZE)) {
                    std::memcpy(s_hold_frame.aligned, output.aligned, MJPEG_OUTPUT_BUFFER_SIZE);
                    s_has_hold_frame = true;
                } else {
                    s_has_hold_frame = false;
                }
                return command_result(command);
            }
            if (poll_finished_ms > poll_started_ms) {
                // An overlay was shown and dismissed. Repaint the clean image to
                // clear the overlay icons and resume clean playback for the remaining time.
                display_driver_push_be_rgb565(
                    reinterpret_cast<uint16_t *>(output.aligned),
                    video_x, video_y, video_w, video_h);
            }
            delay(2);
        }
        if (s_hold_frame.allocate(MJPEG_OUTPUT_BUFFER_SIZE)) {
            std::memcpy(s_hold_frame.aligned, output.aligned, MJPEG_OUTPUT_BUFFER_SIZE);
            s_has_hold_frame = true;
        }
        log_metrics(metrics);
        return PlaybackResult::END_OF_FILE;
    }
    if (media_type != MediaType::VIDEO) {
        file.close();
        sd_mutex_unlock();
        return PlaybackResult::UNSUPPORTED_FRAME;
    }

    AlignedBuffer read_chunk;
    if (!read_chunk.allocate(MJPEG_READ_CHUNK_SIZE)) {
        file.close();
        sd_mutex_unlock();
        return PlaybackResult::OUT_OF_MEMORY;
    }
    MjpegReader reader(frame.aligned, MJPEG_MAX_FRAME_SIZE,
                       read_chunk.aligned, MJPEG_READ_CHUNK_SIZE);
    reader.begin(&file);
    uint32_t next_deadline = micros();
    PlaybackResult final_result = PlaybackResult::END_OF_FILE;

    for (;;) {
        PlaybackCommand command = poll_control(
            metrics, control_poll, false, nullptr,
            video_x, video_y, video_w, video_h);
        if (command != PlaybackCommand::NONE) {
            final_result = command_result(command);
            break;
        }

        const uint32_t read_start = micros();
        const MjpegReadResult read_result = reader.readNext();
        metrics.read_us += static_cast<uint32_t>(micros() - read_start);
        command = poll_control(
            metrics, control_poll, false, nullptr,
            video_x, video_y, video_w, video_h);
        if (command != PlaybackCommand::NONE) {
            final_result = command_result(command);
            break;
        }
        if (read_result != MjpegReadResult::FRAME_READY) {
            if (read_result == MjpegReadResult::END_OF_FILE) {
                final_result = PlaybackResult::END_OF_FILE;
            } else if (read_result == MjpegReadResult::FRAME_TOO_LARGE) {
                final_result = PlaybackResult::FRAME_TOO_LARGE;
            } else {
                final_result = PlaybackResult::IO_ERROR;
            }
            break;
        }
        ++metrics.reads;

        const uint32_t now = micros();
        if (static_cast<int32_t>(now - next_deadline) >
            static_cast<int32_t>(VIDEO_FRAME_PERIOD_US)) {
            next_deadline += VIDEO_FRAME_PERIOD_US;
            ++metrics.skipped;
            while (static_cast<int32_t>(now - next_deadline) >
                   static_cast<int32_t>(VIDEO_FRAME_PERIOD_US)) {
                const uint32_t skip_read_start = micros();
                const MjpegReadResult skip_result = reader.readNext();
                metrics.read_us +=
                    static_cast<uint32_t>(micros() - skip_read_start);
                command = poll_control(
                    metrics, control_poll, false, nullptr,
                    video_x, video_y, video_w, video_h);
                if (command != PlaybackCommand::NONE) {
                    final_result = command_result(command);
                    goto playback_done;
                }
                if (skip_result != MjpegReadResult::FRAME_READY) {
                    if (skip_result == MjpegReadResult::END_OF_FILE) {
                        final_result = PlaybackResult::END_OF_FILE;
                    } else if (skip_result == MjpegReadResult::FRAME_TOO_LARGE) {
                        final_result = PlaybackResult::FRAME_TOO_LARGE;
                    } else {
                        final_result = PlaybackResult::IO_ERROR;
                    }
                    goto playback_done;
                }
                ++metrics.reads;
                next_deadline += VIDEO_FRAME_PERIOD_US;
                ++metrics.skipped;
                delay(1);
            }
            continue;
        }

        final_result = decode_jpeg(
            reader.frameData(), reader.frameSize(), output.aligned, metrics,
            video_x, video_y, video_w, video_h);
        if (final_result != PlaybackResult::END_OF_FILE) break;
        command = poll_control(
            metrics, control_poll, false, nullptr,
            video_x, video_y, video_w, video_h);
        if (command != PlaybackCommand::NONE) {
            final_result = command_result(command);
            break;
        }

        while (static_cast<int32_t>(next_deadline - micros()) > 0) {
            command = poll_control(
                metrics, control_poll, false, nullptr,
                video_x, video_y, video_w, video_h);
            if (command != PlaybackCommand::NONE) {
                final_result = command_result(command);
                goto playback_done;
            }
            delay(1);
        }

        const uint32_t push_start = micros();
        if (metrics.shown == 0 && s_has_hold_frame && transition_effect != TransitionEffect::CUT) {
            transition_run(
                reinterpret_cast<const uint16_t *>(s_hold_frame.aligned),
                reinterpret_cast<const uint16_t *>(output.aligned),
                transition_effect, forward_direction);
        } else {
            display_driver_push_be_rgb565(
                reinterpret_cast<uint16_t *>(output.aligned),
                video_x, video_y, video_w, video_h);
        }
        metrics.push_us += static_cast<uint32_t>(micros() - push_start);
        ++metrics.shown;
        next_deadline += VIDEO_FRAME_PERIOD_US;
        const uint32_t overlay_started = micros();
        command = poll_control(
            metrics, control_poll, true,
            reinterpret_cast<const uint16_t *>(output.aligned),
            video_x, video_y, video_w, video_h);
        if (static_cast<uint32_t>(micros() - overlay_started) >
            VIDEO_FRAME_PERIOD_US) {
            next_deadline = micros();
        }
        if (command != PlaybackCommand::NONE) {
            final_result = command_result(command);
            break;
        }
        if (metrics.shown % VIDEO_METRICS_LOG_INTERVAL == 0) log_metrics(metrics);
    }

playback_done:
    if (metrics.shown > 0 && final_result != PlaybackResult::STOPPED) {
        if (s_hold_frame.allocate(MJPEG_OUTPUT_BUFFER_SIZE)) {
            std::memcpy(s_hold_frame.aligned, output.aligned, MJPEG_OUTPUT_BUFFER_SIZE);
            s_has_hold_frame = true;
        }
    } else {
        s_has_hold_frame = false;
    }
    log_metrics(metrics);
    reader.reset();
    file.close();
    sd_mutex_unlock();
    return final_result;
}

const char *playback_result_message(PlaybackResult result) {
    switch (result) {
        case PlaybackResult::STOPPED: return "Stopped";
        case PlaybackResult::NEXT_REQUESTED: return "Next requested";
        case PlaybackResult::PREV_REQUESTED: return "Previous requested";
        case PlaybackResult::END_OF_FILE: return "End of file";
        case PlaybackResult::OPEN_FAILED: return "Cannot open file";
        case PlaybackResult::OUT_OF_MEMORY: return "Not enough PSRAM";
        case PlaybackResult::FRAME_TOO_LARGE: return "JPEG frame exceeds 256 KB";
        case PlaybackResult::DECODE_FAILED: return "JPEG decode failed";
        case PlaybackResult::UNSUPPORTED_FRAME: return "Frame is larger than display";
        case PlaybackResult::IO_ERROR: return "SD read error";
    }
    return "Unknown playback error";
}
