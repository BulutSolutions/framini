#pragma once

#include <cstddef>
#include <cstdint>

enum class MjpegScanResult {
    NEED_MORE,
    FRAME_READY,
    FRAME_OVERFLOW
};

class MjpegScanner {
public:
    MjpegScanner(uint8_t *frame_buffer, std::size_t capacity);
    void reset();
    MjpegScanResult push(uint8_t byte);
    MjpegScanResult pushChunk(const uint8_t *data, std::size_t len, std::size_t &consumed);
    const uint8_t *frameData() const;
    std::size_t frameSize() const;

private:
    uint8_t *buffer_;
    std::size_t capacity_;
    std::size_t size_;
    uint8_t previous_;
    bool have_previous_;
    bool in_frame_;
};

#ifdef ARDUINO
#include <FS.h>

enum class MjpegReadResult {
    FRAME_READY,
    END_OF_FILE,
    IO_ERROR,
    FRAME_TOO_LARGE
};

class MjpegReader {
public:
    MjpegReader(uint8_t *frame_buffer, std::size_t frame_capacity,
                uint8_t *read_buffer, std::size_t read_capacity);
    void begin(fs::File *file);
    void reset();
    MjpegReadResult readNext();
    const uint8_t *frameData() const;
    std::size_t frameSize() const;

private:
    fs::File *file_;
    MjpegScanner scanner_;
    uint8_t *read_buffer_;
    std::size_t read_capacity_;
    std::size_t read_size_;
    std::size_t read_position_;
};
#endif
