#include "upload_block_buffer.h"

#include <cstring>

void UploadBlockBuffer::attach(uint8_t *storage, std::size_t capacity) {
    storage_ = storage;
    capacity_ = storage == nullptr ? 0 : capacity;
    begin(0);
}

void UploadBlockBuffer::begin(uint64_t file_offset) {
    written_ = 0;
    start_block(file_offset);
}

void UploadBlockBuffer::start_block(uint64_t file_offset) {
    base_offset_ = file_offset;
    fill_ = 0;
    if (capacity_ == 0) {
        limit_ = 0;
        return;
    }
    // End the block on the next capacity-aligned file offset.
    limit_ = capacity_ - static_cast<std::size_t>(file_offset % capacity_);
}

void UploadBlockBuffer::advance(std::size_t count) {
    const std::size_t room = limit_ - fill_;
    fill_ += count > room ? room : count;
}

bool UploadBlockBuffer::flush(Sink sink, void *context) {
    if (fill_ == 0) return true;
    if (sink == nullptr) return false;
    const std::size_t accepted = sink(context, storage_, fill_);
    if (accepted != fill_) return false;
    written_ += fill_;
    start_block(base_offset_ + fill_);
    return true;
}

bool UploadBlockBuffer::append(const uint8_t *data, std::size_t length,
                               Sink sink, void *context) {
    if (!attached()) return length == 0;
    while (length > 0) {
        std::size_t count = space();
        if (count > length) count = length;
        std::memcpy(tail(), data, count);
        advance(count);
        data += count;
        length -= count;
        if (full() && !flush(sink, context)) return false;
    }
    return true;
}
