#include <unity.h>
#include "mjpeg_reader.h"

#include <vector>

MjpegScanResult feed(MjpegScanner &scanner, const std::vector<uint8_t> &bytes) {
    MjpegScanResult result = MjpegScanResult::NEED_MORE;
    for (uint8_t byte : bytes) {
        result = scanner.push(byte);
        if (result != MjpegScanResult::NEED_MORE) return result;
    }
    return result;
}

void test_extracts_complete_frame_and_ignores_prefix() {
    uint8_t frame[16] = {};
    MjpegScanner scanner(frame, sizeof(frame));
    const auto result = feed(scanner, {0x00, 0x11, 0xFF, 0xD8, 0x12, 0x34, 0xFF, 0xD9});
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::FRAME_READY),
                      static_cast<int>(result));
    TEST_ASSERT_EQUAL_UINT32(6, scanner.frameSize());
    const uint8_t expected[] = {0xFF, 0xD8, 0x12, 0x34, 0xFF, 0xD9};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, scanner.frameData(), sizeof(expected));
}

void test_soi_and_eoi_split_across_chunks() {
    uint8_t frame[16] = {};
    MjpegScanner scanner(frame, sizeof(frame));
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::NEED_MORE),
                      static_cast<int>(feed(scanner, {0x99, 0xFF})));
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::NEED_MORE),
                      static_cast<int>(feed(scanner, {0xD8, 0x01, 0x02, 0xFF})));
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::FRAME_READY),
                      static_cast<int>(feed(scanner, {0xD9})));
    TEST_ASSERT_EQUAL_UINT32(6, scanner.frameSize());
}

void test_reports_frame_overflow() {
    uint8_t frame[4] = {};
    MjpegScanner scanner(frame, sizeof(frame));
    const auto result = feed(scanner, {0xFF, 0xD8, 0x01, 0x02, 0x03});
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::FRAME_OVERFLOW),
                      static_cast<int>(result));
}

void test_push_chunk_extracts_frame_and_handles_splits() {
    uint8_t frame[16] = {};
    MjpegScanner scanner(frame, sizeof(frame));
    const uint8_t chunk1[] = {0x00, 0x11, 0xFF, 0xD8, 0x12};
    const uint8_t chunk2[] = {0x34, 0xFF, 0xD9, 0x55};

    std::size_t consumed = 0;
    MjpegScanResult res1 = scanner.pushChunk(chunk1, sizeof(chunk1), consumed);
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::NEED_MORE), static_cast<int>(res1));
    TEST_ASSERT_EQUAL_UINT32(sizeof(chunk1), consumed);

    MjpegScanResult res2 = scanner.pushChunk(chunk2, sizeof(chunk2), consumed);
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::FRAME_READY), static_cast<int>(res2));
    TEST_ASSERT_EQUAL_UINT32(3, consumed); // 0x34, 0xFF, 0xD9
    TEST_ASSERT_EQUAL_UINT32(6, scanner.frameSize());
    const uint8_t expected[] = {0xFF, 0xD8, 0x12, 0x34, 0xFF, 0xD9};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, scanner.frameData(), sizeof(expected));
}

void test_push_chunk_handles_repeated_ff_and_stuffed_bytes() {
    uint8_t frame[32] = {};
    MjpegScanner scanner(frame, sizeof(frame));
    // Chunk with repeated 0xFF before SOI, stuffed 0xFF 0x00 split across chunks, and repeated 0xFF before EOI
    const uint8_t chunk1[] = {0xAA, 0xFF, 0xFF, 0xD8, 0x10, 0xFF};
    const uint8_t chunk2[] = {0x00, 0x20, 0xFF, 0xFF, 0xD9, 0xBB};

    std::size_t consumed = 0;
    MjpegScanResult res1 = scanner.pushChunk(chunk1, sizeof(chunk1), consumed);
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::NEED_MORE), static_cast<int>(res1));
    TEST_ASSERT_EQUAL_UINT32(sizeof(chunk1), consumed);

    MjpegScanResult res2 = scanner.pushChunk(chunk2, sizeof(chunk2), consumed);
    TEST_ASSERT_EQUAL(static_cast<int>(MjpegScanResult::FRAME_READY), static_cast<int>(res2));
    TEST_ASSERT_EQUAL_UINT32(5, consumed); // 0x00, 0x20, 0xFF, 0xFF, 0xD9

    // Expected frame: 0xFF, 0xD8, 0x10, 0xFF, 0x00, 0x20, 0xFF, 0xFF, 0xD9
    const uint8_t expected[] = {0xFF, 0xD8, 0x10, 0xFF, 0x00, 0x20, 0xFF, 0xFF, 0xD9};
    TEST_ASSERT_EQUAL_UINT32(sizeof(expected), scanner.frameSize());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, scanner.frameData(), sizeof(expected));
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_extracts_complete_frame_and_ignores_prefix);
    RUN_TEST(test_soi_and_eoi_split_across_chunks);
    RUN_TEST(test_reports_frame_overflow);
    RUN_TEST(test_push_chunk_extracts_frame_and_handles_splits);
    RUN_TEST(test_push_chunk_handles_repeated_ff_and_stuffed_bytes);
    return UNITY_END();
}
