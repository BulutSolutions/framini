#pragma once

#include <cstddef>
#include <cstdint>

// CO5300 AMOLED over its own QSPI bus.
#define TFT_CS 12
#define TFT_SCK 38
#define TFT_D0 4
#define TFT_D1 5
#define TFT_D2 6
#define TFT_D3 7
#define TFT_RES 39

#define SCREEN_WIDTH 480
#define SCREEN_HEIGHT 480

// CST9217 touch controller.
#define TOUCH_SDA 15
#define TOUCH_SCL 14
#define TOUCH_INT 11
#define TOUCH_RST 40
#define TOUCH_I2C_ADDR 0x5A
#define TOUCH_SAMPLE_INTERVAL_MS 25
#define TOUCH_SAMPLE_QUEUE_LENGTH 16
#define TOUCH_SAMPLER_TASK_CORE 0
#define TOUCH_SAMPLER_TASK_STACK 3072
#define TOUCH_SAMPLER_TASK_PRIORITY 2

// Cross-task settings bridge. Commands are consumed by the Arduino loop task.
#define SETTINGS_COMMAND_QUEUE_LENGTH 8
#define SETTINGS_COMMANDS_PER_DRAIN 4

// SD card on a dedicated SPIClass.
#define SD_MOSI 1
#define SD_SCK 2
#define SD_MISO 3
#define SD_CS 41
// SD SPI clock for normal video playback, download and upload operations.
// Mount is tried at SD_MOUNT_FREQUENCY_HZ first; if that fails, the remaining
// attempts fall back to SD_FALLBACK_FREQUENCY_HZ (the previous 10 MHz clock).
#define SD_MOUNT_FREQUENCY_HZ 20000000U
#define SD_FALLBACK_FREQUENCY_HZ 10000000U
#define VIDEO_DIRECTORY "/videos"
#define PLAYLIST_DIRECTORY "/playlists"

// Local-only browser upload API and SD-backed static web application.
#define LOCAL_SERVER_PORT 80U
#define LOCAL_SERVER_MDNS_HOSTNAME_BASE "framini"
#define LOCAL_SERVER_MAX_STATIC_PATH_LENGTH 256U
#define LOCAL_SERVER_MAX_JSON_BODY_LENGTH 4096U
#define LOCAL_SERVER_SD_LOCK_TIMEOUT_MS 1000U
// Raw POSIX writes are unbuffered. Retry a failed write only briefly within a
// request; chunked upload clients recover by retrying against a newly opened
// descriptor after the server has restored the last durable offset.
#define LOCAL_UPLOAD_SD_WRITE_RETRY_DELAY_MS 10U
#define LOCAL_UPLOAD_SD_WRITE_RETRY_COUNT 3U
#define LOCAL_VIDEO_UPLOAD_CHUNK_BYTES (256U * 1024U)
// Chunk bodies are staged in one PSRAM block and written to the open .part
// file in blocks of this size, ending on block-aligned file offsets.
#define LOCAL_VIDEO_UPLOAD_WRITE_BLOCK_BYTES (32U * 1024U)
// The .part file stays open for the whole session; it is fsynced after at
// least this many newly committed bytes, and always at finalize.
#define LOCAL_VIDEO_UPLOAD_SYNC_INTERVAL_BYTES (4U * 1024U * 1024U)
// A chunk body is aborted only after this long without receiving any byte.
#define LOCAL_VIDEO_UPLOAD_BODY_IDLE_TIMEOUT_MS 10000U
// When an upload opens while a video plays, playback is asked to stop and the
// upload waits up to this long for the SD mutex before answering 503.
#define LOCAL_VIDEO_UPLOAD_PLAYBACK_STOP_WAIT_MS 3000U
// Per-write latency above this counts as a slow SD write in the chunk log.
#define LOCAL_VIDEO_UPLOAD_SLOW_WRITE_MS 20U
#define LOCAL_VIDEO_UPLOAD_SESSION_ID_HEX_LENGTH 16U
#define LOCAL_SERVER_CLIENT_WRITE_STALL_TIMEOUT_MS 10000U
// Measures only time spent waiting for the next multipart video chunk. The
// watchdog is paused while a received chunk is processed so device-side SD
// latency is governed separately by the bounded write retry policy above.
// 35 seconds tolerates a slow phone or brief Wi-Fi hiccup while still releasing
// the Wi-Fi owner and SD mutex promptly when a client actually goes silent.
#define LOCAL_UPLOAD_IDLE_TIMEOUT_MS 35000U
// Browser/catalog limits.
#define CATALOG_MAX_FILES 128

// File names accepted by the SD card media manager.
#define VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH 128U

// Shared semantic colors. These RGB565 boot constants remain available before
// preferences and LVGL load.
constexpr uint32_t UI_COLOR_BLACK = 0x000000;
constexpr uint32_t UI_COLOR_WHITE = 0xFFFFFF;
constexpr uint32_t UI_COLOR_ERROR = 0xFF5A5F;

struct UiThemePalette {
    uint32_t signature;
    uint32_t text;
    uint32_t text_dim;
    const char *name;
};

constexpr std::size_t UI_THEME_DEFAULT_INDEX = 0;
constexpr UiThemePalette UI_THEME_PALETTES[] = {
    {0xFF2BD1, 0xFFD6F6, 0x3D7F87, "Neon"},
    {0xFF6EC7, 0xFFD6EF, 0x3A8176, "Vapor"},
    {0x00E5FF, 0xD6FAFF, 0xB3509E, "Circuit"},
    {0x00FF9C, 0xD6FFEF, 0x6D7D38, "Matrix"},
    {0x7CFF00, 0xEAFFD6, 0x3D7F87, "Toxic"},
    {0xC6FF00, 0xF5FFD6, 0x9859C7, "Voltage"},
    {0xB14BFF, 0xEDD6FF, 0x3A8176, "Plasma"},
    {0xFFC400, 0xFFF5D6, 0xB3509E, "Blaze"},
    {0x00A2FF, 0xD6F0FF, 0xB65290, "Deep"},
};
constexpr std::size_t UI_THEME_PALETTE_COUNT =
    sizeof(UI_THEME_PALETTES) / sizeof(UI_THEME_PALETTES[0]);
constexpr uint32_t UI_COLOR_DEFAULT_ACCENT =
    UI_THEME_PALETTES[UI_THEME_DEFAULT_INDEX].signature;

constexpr uint16_t ui_color_rgb565(uint32_t rgb) {
    return static_cast<uint16_t>(
        (((rgb >> 16) & 0xF8U) << 8) |
        (((rgb >> 8) & 0xFCU) << 3) |
        ((rgb & 0xFFU) >> 3));
}

constexpr uint16_t UI_BOOT_BACKGROUND =
    ui_color_rgb565(UI_COLOR_BLACK);
constexpr uint16_t UI_BOOT_TEXT_PRIMARY =
    ui_color_rgb565(UI_COLOR_WHITE);
constexpr uint16_t UI_BOOT_TEXT_SECONDARY =
    ui_color_rgb565(UI_COLOR_DEFAULT_ACCENT);
constexpr uint16_t UI_BOOT_ERROR =
    ui_color_rgb565(UI_COLOR_ERROR);

// UI geometry for the 480x480 round-corner AMOLED.
constexpr int16_t UI_SAFE_INSET = 24;
constexpr int16_t UI_CORNER_INSET = 28;
constexpr int16_t UI_HEADER_BOTTOM = 76;
constexpr int16_t UI_LIST_TOP = 84;
constexpr int16_t UI_ROW_HEIGHT = 64;
constexpr int16_t UI_ROW_VISIBLE_HEIGHT = 60;
constexpr int16_t UI_ROW_X = 24;
constexpr int16_t UI_ROW_WIDTH = 432;
constexpr int16_t UI_ROW_RADIUS = 12;
constexpr int16_t UI_ICON_TILE_SIZE = 44;
constexpr int16_t UI_ICON_RADIUS = 10;
constexpr int16_t UI_LIST_BOTTOM = SCREEN_HEIGHT - UI_SAFE_INSET;
constexpr int16_t UI_PRIMARY_BUTTON_X = 120;
constexpr int16_t UI_PRIMARY_BUTTON_Y = 326;
constexpr int16_t UI_PRIMARY_BUTTON_WIDTH = 240;
constexpr int16_t UI_PRIMARY_BUTTON_HEIGHT = 60;
constexpr int16_t UI_PRIMARY_BUTTON_RADIUS = 16;
constexpr int16_t UI_BROWSER_TAP_MOVE_THRESHOLD = 10;

constexpr uint16_t UI_PRESS_FEEDBACK_MS = 85;
constexpr uint32_t UI_SD_PRESENCE_PROBE_INTERVAL_MS = 3000U;
constexpr uint8_t UI_SD_PRESENCE_PROBE_FAILURE_THRESHOLD = 3U;

// MJPEG playback.
#define VIDEO_TARGET_FPS 8U
#define VIDEO_FRAME_PERIOD_US (1000000U / VIDEO_TARGET_FPS)
#define MJPEG_READ_CHUNK_SIZE 4096U
#define MJPEG_MAX_FRAME_SIZE (256U * 1024U)
#define MJPEG_OUTPUT_BUFFER_SIZE (SCREEN_WIDTH * SCREEN_HEIGHT * 2U)
#define VIDEO_METRICS_LOG_INTERVAL 30U
