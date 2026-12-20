#pragma once

#include <cstddef>
#include <cstdint>

// Hardware-free staging buffer for the local video upload write path.
//
// Incoming HTTP body bytes are gathered into one caller-owned block (PSRAM on
// the device) and handed to a sink in large writes. Each block ends on a file
// offset that is a multiple of the block capacity, so after the first block
// every SD write is capacity-sized and capacity-aligned (the SD sees
// multi-sector writes instead of one sector per network segment). flush()
// writes the remainder so a chunk can end on an exact, committed byte.
class UploadBlockBuffer {
public:
    // Returns the number of bytes the sink accepted; anything short of
    // `length` is treated as a write failure.
    using Sink = std::size_t (*)(void *context, const uint8_t *data,
                                 std::size_t length);

    UploadBlockBuffer() = default;

    void attach(uint8_t *storage, std::size_t capacity);
    bool attached() const { return storage_ != nullptr && capacity_ > 0; }
    std::size_t capacity() const { return capacity_; }

    // Starts staging at `file_offset` (the committed offset of the chunk).
    void begin(uint64_t file_offset);

    // File offset of the first staged byte and of the next byte to stage.
    uint64_t base_offset() const { return base_offset_; }
    uint64_t end_offset() const { return base_offset_ + fill_; }
    std::size_t fill() const { return fill_; }

    // Bytes the current block can still take before it must be written.
    std::size_t space() const { return limit_ - fill_; }
    bool full() const { return fill_ == limit_; }

    // Direct-fill interface: receive into tail(), then advance() by the count.
    uint8_t *tail() { return storage_ + fill_; }
    void advance(std::size_t count);

    // Copies data, writing every block that fills up. Returns false on the
    // first sink failure; `written` reports how many staged bytes reached the
    // sink in total since begin().
    bool append(const uint8_t *data, std::size_t length, Sink sink,
                void *context);

    // Writes whatever is staged (possibly a short tail block).
    bool flush(Sink sink, void *context);

    uint64_t written() const { return written_; }

private:
    void start_block(uint64_t file_offset);

    uint8_t *storage_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t limit_ = 0;
    std::size_t fill_ = 0;
    uint64_t base_offset_ = 0;
    uint64_t written_ = 0;
};

// Durability policy: fsync once at least `interval` bytes were committed
// since the last successful fsync.
inline bool upload_sync_due(uint64_t committed_offset, uint64_t synced_offset,
                            uint64_t interval) {
    return committed_offset > synced_offset &&
        committed_offset - synced_offset >= interval;
}
