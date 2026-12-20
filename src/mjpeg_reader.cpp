#include "mjpeg_reader.h"
#include <cstring>

MjpegScanner::MjpegScanner(uint8_t *frame_buffer, std::size_t capacity)
    : buffer_(frame_buffer), capacity_(capacity), size_(0), previous_(0),
      have_previous_(false), in_frame_(false) {}

void MjpegScanner::reset() {
    size_ = 0;
    previous_ = 0;
    have_previous_ = false;
    in_frame_ = false;
}

MjpegScanResult MjpegScanner::push(uint8_t byte) {
    if (!in_frame_) {
        if (have_previous_ && previous_ == 0xFF && byte == 0xD8) {
            if (capacity_ < 2) return MjpegScanResult::FRAME_OVERFLOW;
            buffer_[0] = 0xFF;
            buffer_[1] = 0xD8;
            size_ = 2;
            in_frame_ = true;
        }
        previous_ = byte;
        have_previous_ = true;
        return MjpegScanResult::NEED_MORE;
    }

    if (size_ >= capacity_) return MjpegScanResult::FRAME_OVERFLOW;
    buffer_[size_++] = byte;
    const bool is_eoi = previous_ == 0xFF && byte == 0xD9;
    previous_ = byte;
    if (is_eoi) {
        in_frame_ = false;
        have_previous_ = false;
        return MjpegScanResult::FRAME_READY;
    }
    return MjpegScanResult::NEED_MORE;
}

MjpegScanResult MjpegScanner::pushChunk(const uint8_t *data, std::size_t len, std::size_t &consumed) {
    consumed = 0;
    while (consumed < len) {
        if (!in_frame_) {
            if (have_previous_ && previous_ == 0xFF && data[consumed] == 0xD8) {
                if (capacity_ < 2) return MjpegScanResult::FRAME_OVERFLOW;
                buffer_[0] = 0xFF;
                buffer_[1] = 0xD8;
                size_ = 2;
                in_frame_ = true;
                previous_ = 0xD8;
                have_previous_ = true;
                ++consumed;
                continue;
            }

            const uint8_t *cur = data + consumed;
            const std::size_t rem = len - consumed;
            const uint8_t *next_ff = static_cast<const uint8_t *>(std::memchr(cur, 0xFF, rem));
            if (next_ff == nullptr) {
                if (rem > 0) {
                    previous_ = data[len - 1];
                    have_previous_ = true;
                }
                consumed = len;
                return MjpegScanResult::NEED_MORE;
            }

            const std::size_t ff_idx = static_cast<std::size_t>(next_ff - data);
            consumed = ff_idx + 1; // consumed up through 0xFF
            previous_ = 0xFF;
            have_previous_ = true;

            if (consumed < len) {
                if (data[consumed] == 0xD8) {
                    if (capacity_ < 2) return MjpegScanResult::FRAME_OVERFLOW;
                    buffer_[0] = 0xFF;
                    buffer_[1] = 0xD8;
                    size_ = 2;
                    in_frame_ = true;
                    previous_ = 0xD8;
                    have_previous_ = true;
                    ++consumed;
                } else {
                    previous_ = data[consumed];
                    have_previous_ = true;
                    ++consumed;
                }
            }
            continue;
        }

        // in_frame_ == true
        if (have_previous_ && previous_ == 0xFF && data[consumed] == 0xD9) {
            if (size_ >= capacity_) return MjpegScanResult::FRAME_OVERFLOW;
            buffer_[size_++] = 0xD9;
            in_frame_ = false;
            have_previous_ = false;
            previous_ = 0xD9;
            ++consumed;
            return MjpegScanResult::FRAME_READY;
        }

        const uint8_t *cur = data + consumed;
        const std::size_t rem = len - consumed;
        const uint8_t *next_ff = static_cast<const uint8_t *>(std::memchr(cur, 0xFF, rem));
        if (next_ff == nullptr) {
            if (rem > capacity_ - size_) {
                const std::size_t copy_len = capacity_ - size_;
                if (copy_len > 0) std::memcpy(buffer_ + size_, cur, copy_len);
                consumed += copy_len;
                size_ = capacity_;
                return MjpegScanResult::FRAME_OVERFLOW;
            }
            std::memcpy(buffer_ + size_, cur, rem);
            size_ += rem;
            previous_ = data[len - 1];
            have_previous_ = true;
            consumed = len;
            return MjpegScanResult::NEED_MORE;
        }

        const std::size_t non_ff_count = static_cast<std::size_t>(next_ff - cur);
        if (non_ff_count > 0) {
            if (non_ff_count > capacity_ - size_) {
                const std::size_t copy_len = capacity_ - size_;
                if (copy_len > 0) std::memcpy(buffer_ + size_, cur, copy_len);
                consumed += copy_len;
                size_ = capacity_;
                return MjpegScanResult::FRAME_OVERFLOW;
            }
            std::memcpy(buffer_ + size_, cur, non_ff_count);
            size_ += non_ff_count;
        }

        if (size_ >= capacity_) return MjpegScanResult::FRAME_OVERFLOW;
        buffer_[size_++] = 0xFF;
        previous_ = 0xFF;
        have_previous_ = true;
        consumed = static_cast<std::size_t>(next_ff - data) + 1; // pointing to byte after 0xFF

        if (consumed < len) {
            const uint8_t next_b = data[consumed];
            if (size_ >= capacity_) return MjpegScanResult::FRAME_OVERFLOW;
            buffer_[size_++] = next_b;
            previous_ = next_b;
            have_previous_ = true;
            ++consumed;
            if (next_b == 0xD9) {
                in_frame_ = false;
                have_previous_ = false;
                return MjpegScanResult::FRAME_READY;
            }
        }
    }
    return MjpegScanResult::NEED_MORE;
}

const uint8_t *MjpegScanner::frameData() const { return buffer_; }
std::size_t MjpegScanner::frameSize() const { return size_; }

#ifdef ARDUINO
MjpegReader::MjpegReader(uint8_t *frame_buffer, std::size_t frame_capacity,
                         uint8_t *read_buffer, std::size_t read_capacity)
    : file_(nullptr), scanner_(frame_buffer, frame_capacity),
      read_buffer_(read_buffer), read_capacity_(read_capacity),
      read_size_(0), read_position_(0) {}

void MjpegReader::begin(fs::File *file) {
    reset();
    file_ = file;
}

void MjpegReader::reset() {
    file_ = nullptr;
    scanner_.reset();
    read_size_ = 0;
    read_position_ = 0;
}

MjpegReadResult MjpegReader::readNext() {
    if (read_capacity_ == 0 || file_ == nullptr || !*file_) return MjpegReadResult::IO_ERROR;
    for (;;) {
        if (read_position_ >= read_size_) {
            const std::size_t position = file_->position();
            const std::size_t file_size = file_->size();
            if (position >= file_size) return MjpegReadResult::END_OF_FILE;

            const std::size_t remaining = file_size - position;
            const std::size_t expected =
                remaining < read_capacity_ ? remaining : read_capacity_;
            const std::size_t count = file_->read(read_buffer_, expected);
            if (count != expected) return MjpegReadResult::IO_ERROR;
            read_size_ = count;
            read_position_ = 0;
        }
        std::size_t consumed = 0;
        const MjpegScanResult result = scanner_.pushChunk(
            read_buffer_ + read_position_,
            read_size_ - read_position_,
            consumed);
        read_position_ += consumed;
        if (result == MjpegScanResult::FRAME_READY) return MjpegReadResult::FRAME_READY;
        if (result == MjpegScanResult::FRAME_OVERFLOW) {
            return MjpegReadResult::FRAME_TOO_LARGE;
        }
    }
}

const uint8_t *MjpegReader::frameData() const { return scanner_.frameData(); }
std::size_t MjpegReader::frameSize() const { return scanner_.frameSize(); }
#endif
