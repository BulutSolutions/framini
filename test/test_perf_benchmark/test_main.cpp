#include <unity.h>
#include "file_catalog.h"
#include "mjpeg_reader.h"

#include <chrono>
#include <vector>
#include <string>
#include <random>
#include <cstdio>

void test_benchmark_file_catalog_filter_sort() {
    std::vector<std::string> paths;
    paths.reserve(500);
    const char *exts[] = {".avi", ".AVI", ".jpg", ".JPG", ".jpeg", ".JPEG", ".mp4", ".png", ".txt", ".bin"};
    for (int i = 0; i < 500; ++i) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "/videos/video_clip_%04d_sample%s", (i * 37) % 500, exts[i % 10]);
        paths.push_back(buf);
    }

    const auto start = std::chrono::high_resolution_clock::now();
    constexpr int kIterations = 100;
    std::size_t total_items = 0;
    for (int it = 0; it < kIterations; ++it) {
        auto sorted = file_catalog_filter_sort(paths, 200);
        total_items += sorted.size();
    }
    const auto end = std::chrono::high_resolution_clock::now();
    const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();

    std::printf("\n[BENCHMARK] file_catalog_filter_sort (500 paths x %d iters): %lld us (%.2f us/op, %zu items)\n",
                kIterations, static_cast<long long>(elapsed_us), static_cast<double>(elapsed_us) / kIterations, total_items / kIterations);

    TEST_ASSERT_GREATER_THAN(0, total_items);
}

void test_benchmark_mjpeg_scanner_throughput() {
    // Generate synthetic 2MB MJPEG payload with 20 frames
    std::vector<uint8_t> mjpeg_data;
    mjpeg_data.reserve(2 * 1024 * 1024);
    for (int f = 0; f < 20; ++f) {
        mjpeg_data.push_back(0xFF);
        mjpeg_data.push_back(0xD8); // SOI
        for (int i = 0; i < 100000; ++i) {
            // Mostly normal payload with occasional 0xFF marker-like bytes
            if (i % 2500 == 0) {
                mjpeg_data.push_back(0xFF);
                mjpeg_data.push_back(0x00); // Stuffed byte
            } else {
                mjpeg_data.push_back(static_cast<uint8_t>(i & 0xFE));
            }
        }
        mjpeg_data.push_back(0xFF);
        mjpeg_data.push_back(0xD9); // EOI
    }

    std::vector<uint8_t> frame_buf(256 * 1024);
    MjpegScanner scanner(frame_buf.data(), frame_buf.size());

    const auto start = std::chrono::high_resolution_clock::now();
    int frames_found = 0;
    constexpr int kPasses = 5;
    for (int pass = 0; pass < kPasses; ++pass) {
        scanner.reset();
        for (uint8_t b : mjpeg_data) {
            if (scanner.push(b) == MjpegScanResult::FRAME_READY) {
                ++frames_found;
            }
        }
    }
    const auto end = std::chrono::high_resolution_clock::now();
    const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    const double total_mb = (mjpeg_data.size() * kPasses) / (1024.0 * 1024.0);
    const double mb_per_sec = (total_mb / (elapsed_us / 1000000.0));

    std::printf("\n[BENCHMARK] MjpegScanner push (%.1f MB scanned): %lld us (%.2f MB/s, %d frames)\n",
                total_mb, static_cast<long long>(elapsed_us), mb_per_sec, frames_found);

    TEST_ASSERT_EQUAL(20 * kPasses, frames_found);
}

void test_benchmark_mjpeg_scanner_push_chunk() {
    std::vector<uint8_t> mjpeg_data;
    mjpeg_data.reserve(2 * 1024 * 1024);
    for (int f = 0; f < 20; ++f) {
        mjpeg_data.push_back(0xFF);
        mjpeg_data.push_back(0xD8);
        for (int i = 0; i < 100000; ++i) {
            if (i % 2500 == 0) {
                mjpeg_data.push_back(0xFF);
                mjpeg_data.push_back(0x00);
            } else {
                mjpeg_data.push_back(static_cast<uint8_t>(i & 0xFE));
            }
        }
        mjpeg_data.push_back(0xFF);
        mjpeg_data.push_back(0xD9);
    }

    std::vector<uint8_t> frame_buf(256 * 1024);
    MjpegScanner scanner(frame_buf.data(), frame_buf.size());

    const auto start = std::chrono::high_resolution_clock::now();
    int frames_found = 0;
    constexpr int kPasses = 5;
    constexpr std::size_t kChunkSize = 16384; // 16KB SD read chunk

    for (int pass = 0; pass < kPasses; ++pass) {
        scanner.reset();
        std::size_t offset = 0;
        while (offset < mjpeg_data.size()) {
            std::size_t chunk_len = std::min(kChunkSize, mjpeg_data.size() - offset);
            std::size_t in_chunk_pos = 0;
            while (in_chunk_pos < chunk_len) {
                std::size_t consumed = 0;
                MjpegScanResult res = scanner.pushChunk(
                    mjpeg_data.data() + offset + in_chunk_pos,
                    chunk_len - in_chunk_pos,
                    consumed);
                in_chunk_pos += consumed;
                if (res == MjpegScanResult::FRAME_READY) {
                    ++frames_found;
                }
            }
            offset += chunk_len;
        }
    }
    const auto end = std::chrono::high_resolution_clock::now();
    const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    const double total_mb = (mjpeg_data.size() * kPasses) / (1024.0 * 1024.0);
    const double mb_per_sec = (total_mb / (elapsed_us / 1000000.0));

    std::printf("\n[BENCHMARK] MjpegScanner pushChunk (%.1f MB scanned): %lld us (%.2f MB/s, %d frames)\n",
                total_mb, static_cast<long long>(elapsed_us), mb_per_sec, frames_found);

    TEST_ASSERT_EQUAL(20 * kPasses, frames_found);
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_benchmark_file_catalog_filter_sort);
    RUN_TEST(test_benchmark_mjpeg_scanner_throughput);
    RUN_TEST(test_benchmark_mjpeg_scanner_push_chunk);
    return UNITY_END();
}
