#include <unity.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "upload_block_buffer.h"

namespace {
struct FakeFile {
    std::vector<uint8_t> bytes;
    std::vector<std::size_t> write_sizes;
    std::vector<uint64_t> write_offsets;
    std::size_t fail_after_bytes = SIZE_MAX;  // short write once exceeded
};

std::size_t fake_sink(void *context, const uint8_t *data,
                      std::size_t length) {
    FakeFile &file = *static_cast<FakeFile *>(context);
    std::size_t accepted = length;
    if (file.bytes.size() + length > file.fail_after_bytes) {
        accepted = file.fail_after_bytes > file.bytes.size()
            ? file.fail_after_bytes - file.bytes.size()
            : 0;
    }
    file.write_offsets.push_back(file.bytes.size());
    file.write_sizes.push_back(accepted);
    file.bytes.insert(file.bytes.end(), data, data + accepted);
    return accepted;
}

std::vector<uint8_t> pattern(std::size_t length, uint8_t seed) {
    std::vector<uint8_t> data(length);
    for (std::size_t i = 0; i < length; ++i) {
        data[i] = static_cast<uint8_t>(seed + i * 7U);
    }
    return data;
}

// Feeds `data` in network-sized pieces (1436 B, like a TCP segment).
bool feed(UploadBlockBuffer &buffer, const std::vector<uint8_t> &data,
          FakeFile &file, std::size_t piece = 1436) {
    for (std::size_t at = 0; at < data.size(); at += piece) {
        const std::size_t count =
            data.size() - at < piece ? data.size() - at : piece;
        if (!buffer.append(data.data() + at, count, fake_sink, &file)) {
            return false;
        }
    }
    return true;
}
}  // namespace

void test_aligned_chunk_writes_only_full_blocks() {
    constexpr std::size_t kBlock = 32 * 1024;
    std::vector<uint8_t> storage(kBlock);
    UploadBlockBuffer buffer;
    buffer.attach(storage.data(), storage.size());
    FakeFile file;

    const std::vector<uint8_t> chunk = pattern(256 * 1024, 3);
    buffer.begin(0);
    TEST_ASSERT_TRUE(feed(buffer, chunk, file));
    TEST_ASSERT_TRUE(buffer.flush(fake_sink, &file));

    TEST_ASSERT_EQUAL_UINT32(8, file.write_sizes.size());
    for (std::size_t i = 0; i < file.write_sizes.size(); ++i) {
        TEST_ASSERT_EQUAL_UINT32(kBlock, file.write_sizes[i]);
        TEST_ASSERT_EQUAL_UINT32(i * kBlock, file.write_offsets[i]);
    }
    TEST_ASSERT_EQUAL_UINT64(chunk.size(), buffer.written());
    TEST_ASSERT_EQUAL_UINT64(chunk.size(), buffer.end_offset());
    TEST_ASSERT_TRUE(file.bytes == chunk);
}

void test_tail_is_written_at_chunk_end_and_next_chunk_realigns() {
    constexpr std::size_t kBlock = 32 * 1024;
    std::vector<uint8_t> storage(kBlock);
    UploadBlockBuffer buffer;
    buffer.attach(storage.data(), storage.size());
    FakeFile file;

    // A short final chunk leaves an unaligned committed offset.
    const std::vector<uint8_t> first = pattern(40000, 9);
    buffer.begin(0);
    TEST_ASSERT_TRUE(feed(buffer, first, file));
    TEST_ASSERT_TRUE(buffer.flush(fake_sink, &file));
    TEST_ASSERT_EQUAL_UINT32(2, file.write_sizes.size());
    TEST_ASSERT_EQUAL_UINT32(kBlock, file.write_sizes[0]);
    TEST_ASSERT_EQUAL_UINT32(40000 - kBlock, file.write_sizes[1]);

    // The next chunk first fills up to the 64 KiB boundary, then full blocks.
    const std::vector<uint8_t> second = pattern(100000, 1);
    buffer.begin(first.size());
    TEST_ASSERT_TRUE(feed(buffer, second, file, 4096));
    TEST_ASSERT_TRUE(buffer.flush(fake_sink, &file));
    TEST_ASSERT_EQUAL_UINT32(2 * kBlock - 40000, file.write_sizes[2]);
    TEST_ASSERT_EQUAL_UINT32(2 * kBlock, file.write_offsets[3]);
    TEST_ASSERT_EQUAL_UINT32(kBlock, file.write_sizes[3]);
    TEST_ASSERT_EQUAL_UINT64(second.size(), buffer.written());

    std::vector<uint8_t> expected = first;
    expected.insert(expected.end(), second.begin(), second.end());
    TEST_ASSERT_TRUE(file.bytes == expected);
}

void test_direct_fill_interface_respects_block_boundary() {
    constexpr std::size_t kBlock = 4096;
    std::vector<uint8_t> storage(kBlock);
    UploadBlockBuffer buffer;
    buffer.attach(storage.data(), storage.size());
    FakeFile file;

    buffer.begin(1000);
    TEST_ASSERT_EQUAL_UINT32(kBlock - 1000, buffer.space());
    std::memset(buffer.tail(), 0xAB, buffer.space());
    buffer.advance(buffer.space() + 50);  // over-advance is clamped
    TEST_ASSERT_TRUE(buffer.full());
    TEST_ASSERT_TRUE(buffer.flush(fake_sink, &file));
    TEST_ASSERT_EQUAL_UINT32(kBlock - 1000, file.bytes.size());
    TEST_ASSERT_EQUAL_UINT64(kBlock, buffer.base_offset());
    TEST_ASSERT_EQUAL_UINT32(kBlock, buffer.space());
}

void test_short_sink_write_reports_failure_and_bytes_written() {
    constexpr std::size_t kBlock = 32 * 1024;
    std::vector<uint8_t> storage(kBlock);
    UploadBlockBuffer buffer;
    buffer.attach(storage.data(), storage.size());
    FakeFile file;
    file.fail_after_bytes = kBlock + 300;  // like a FatFs short write

    buffer.begin(0);
    TEST_ASSERT_FALSE(feed(buffer, pattern(256 * 1024, 5), file));
    // Only the first full block counts as written; the short write does not.
    TEST_ASSERT_EQUAL_UINT64(kBlock, buffer.written());
}

void test_unattached_buffer_rejects_data() {
    UploadBlockBuffer buffer;
    FakeFile file;
    const uint8_t byte = 1;
    TEST_ASSERT_FALSE(buffer.attached());
    TEST_ASSERT_FALSE(buffer.append(&byte, 1, fake_sink, &file));
    TEST_ASSERT_TRUE(buffer.append(&byte, 0, fake_sink, &file));
    TEST_ASSERT_TRUE(buffer.flush(fake_sink, &file));
}

void test_sync_policy() {
    constexpr uint64_t kInterval = 4ULL * 1024ULL * 1024ULL;
    TEST_ASSERT_FALSE(upload_sync_due(0, 0, kInterval));
    TEST_ASSERT_FALSE(upload_sync_due(kInterval - 1, 0, kInterval));
    TEST_ASSERT_TRUE(upload_sync_due(kInterval, 0, kInterval));
    TEST_ASSERT_FALSE(upload_sync_due(kInterval + 10, kInterval, kInterval));
    TEST_ASSERT_TRUE(upload_sync_due(3 * kInterval, kInterval, kInterval));
    // A committed offset that went backwards never triggers a sync.
    TEST_ASSERT_FALSE(upload_sync_due(10, 20, kInterval));
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_aligned_chunk_writes_only_full_blocks);
    RUN_TEST(test_tail_is_written_at_chunk_end_and_next_chunk_realigns);
    RUN_TEST(test_direct_fill_interface_respects_block_boundary);
    RUN_TEST(test_short_sink_write_reports_failure_and_bytes_written);
    RUN_TEST(test_unattached_buffer_rejects_data);
    RUN_TEST(test_sync_policy);
    return UNITY_END();
}
