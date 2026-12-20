#include "sd_card.h"
#include "config.h"
#include "media_directory_policy.h"

#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {
SPIClass s_sd_spi(HSPI);
SdStatus s_status = SdStatus::UNINITIALIZED;
bool s_spi_started = false;
uint32_t s_frequency_hz = 0;

constexpr uint8_t kMountAttemptCount = 3;
constexpr uint32_t kChipSelectSettleMs = 10;
constexpr uint32_t kRetryDelaysMs[kMountAttemptCount - 1] = {100, 250};
constexpr char kSdVfsMountpoint[] = "/sd";

void stop_sd_interface() {
    SD.end();

    // Keep the card deselected while the SPI pins/peripheral are detached.
    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);
    if (s_spi_started) {
        s_sd_spi.end();
        s_spi_started = false;
    }
}

bool mount_once(uint8_t attempt, uint32_t frequency_hz) {
    // Make CS inactive before enabling the clock/data pins. Arduino-ESP32 then
    // supplies the required idle clocks and performs card identification at
    // 400 kHz internally; frequency_hz is the post-init I/O clock.
    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);
    s_sd_spi.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
    s_spi_started = true;
    delay(kChipSelectSettleMs);

    Serial.printf(
        "[sd] mount attempt %u/%u (I/O clock %lu Hz)\n",
        static_cast<unsigned>(attempt + 1),
        static_cast<unsigned>(kMountAttemptCount),
        static_cast<unsigned long>(frequency_hz));
    if (!SD.begin(SD_CS, s_sd_spi, frequency_hz, kSdVfsMountpoint)) {
        Serial.printf(
            "[sd] mount attempt %u/%u failed\n",
            static_cast<unsigned>(attempt + 1),
            static_cast<unsigned>(kMountAttemptCount));
        return false;
    }

    s_status = SdStatus::MOUNTED;
    if (!ensure_media_directory(SD, VIDEO_DIRECTORY)) {
        Serial.println("[sd] media directory unavailable; existing paths were preserved");
    }
    Serial.printf(
        "[sd] mounted, card size=%llu MB\n",
        SD.cardSize() / (1024ULL * 1024ULL));
    return true;
}

bool mount_with_retries() {
    for (uint8_t attempt = 0; attempt < kMountAttemptCount; ++attempt) {
        stop_sd_interface();
        if (attempt > 0) {
            const uint32_t retry_delay_ms = kRetryDelaysMs[attempt - 1];
            Serial.printf(
                "[sd] retrying after %lu ms with a clean SPI bus\n",
                static_cast<unsigned long>(retry_delay_ms));
            delay(retry_delay_ms);
        }

        // First attempt at the fast clock; later attempts fall back to the
        // proven slower clock in case the card or wiring cannot keep up.
        const uint32_t frequency_hz =
            attempt == 0 ? SD_MOUNT_FREQUENCY_HZ : SD_FALLBACK_FREQUENCY_HZ;
        if (attempt == 1 && frequency_hz != SD_MOUNT_FREQUENCY_HZ) {
            Serial.printf(
                "[sd] mount at %lu Hz failed; falling back to %lu Hz\n",
                static_cast<unsigned long>(SD_MOUNT_FREQUENCY_HZ),
                static_cast<unsigned long>(frequency_hz));
        }
        if (mount_once(attempt, frequency_hz)) {
            s_frequency_hz = frequency_hz;
            return true;
        }
    }

    // Leave a failed interface fully stopped so a later user-requested retry
    // starts from the same known state as boot.
    stop_sd_interface();
    s_status = SdStatus::MOUNT_FAILED;
    Serial.println("[sd] mount failed after all attempts");
    return false;
}
}

bool sd_card_mount() {
    return mount_with_retries();
}

bool sd_card_retry() {
    Serial.println("[sd] user-requested mount retry");
    return mount_with_retries();
}

void sd_card_unmount() {
    stop_sd_interface();
    s_status = SdStatus::UNINITIALIZED;
}

void sd_card_mark_removed() {
    s_status = SdStatus::MOUNT_FAILED;
}

uint32_t sd_card_frequency_hz() {
    return s_status == SdStatus::MOUNTED ? s_frequency_hz : 0;
}

SdStatus sd_card_status() {
    return s_status;
}

const char *sd_card_status_message() {
    switch (s_status) {
        case SdStatus::MOUNTED: return "SD card mounted";
        case SdStatus::MOUNT_FAILED: return "SD mount failed";
        default: return "SD not initialized";
    }
}

int sd_file_open_for_write(const char *path, bool append) {
    if (path == nullptr || path[0] != '/') {
        errno = EINVAL;
        return -1;
    }

    const std::string vfs_path = std::string(kSdVfsMountpoint) + path;
    const int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
    const int fd = ::open(vfs_path.c_str(), flags, 0666);
    if (fd < 0) {
        Serial.println("[sd] open failed");
    }
    return fd;
}

std::size_t sd_file_write(int fd, const uint8_t *data, std::size_t length) {
    if (fd < 0 || data == nullptr || length == 0) return 0;
    const ssize_t result = ::write(fd, data, length);
    if (result < 0) {
        Serial.printf("[sd] write failed: errno=%d (%s)\n", errno,
                      std::strerror(errno));
        return 0;
    }
    return static_cast<std::size_t>(result);
}

bool sd_file_truncate(const char *path, uint64_t length) {
    if (path == nullptr || path[0] != '/') {
        errno = EINVAL;
        return false;
    }

    const off_t target_length = static_cast<off_t>(length);
    if (target_length < 0 ||
        static_cast<uint64_t>(target_length) != length) {
        errno = EOVERFLOW;
        return false;
    }

    const std::string vfs_path = std::string(kSdVfsMountpoint) + path;
    const int fd = ::open(vfs_path.c_str(), O_WRONLY);
    if (fd < 0) {
        Serial.println("[sd] open for truncate failed");
        return false;
    }

    struct stat status = {};
    const bool inspected = ::fstat(fd, &status) == 0;
    const int inspect_errno = inspected ? 0 : errno;
    // Never extend a short partial file with zeroes. Such a file cannot be
    // safely restored to a later confirmed offset.
    const bool large_enough =
        inspected && status.st_size >= target_length;
    const bool truncated =
        large_enough && ::ftruncate(fd, target_length) == 0;
    const int truncate_errno = truncated ? 0 : errno;
    const bool synced = truncated && ::fsync(fd) == 0;
    const int sync_errno = synced ? 0 : errno;
    const bool closed = ::close(fd) == 0;
    const int close_errno = closed ? 0 : errno;

    if (!inspected) {
        Serial.println("[sd] fstat before truncate failed");
    } else if (!large_enough) {
        Serial.println("[sd] refusing to extend file");
    } else if (!truncated) {
        Serial.println("[sd] truncate failed");
    } else if (!synced) {
        Serial.println("[sd] fsync after truncate failed");
    }
    if (!closed) {
        Serial.println("[sd] close after truncate failed");
    }
    return truncated && synced && closed;
}

bool sd_file_sync_and_close(int &fd) {
    if (fd < 0) return false;

    const int descriptor = fd;
    fd = -1;
    const bool synced = ::fsync(descriptor) == 0;
    const int sync_errno = synced ? 0 : errno;
    const bool closed = ::close(descriptor) == 0;
    const int close_errno = closed ? 0 : errno;
    if (!synced) {
        Serial.printf("[sd] fsync failed: errno=%d (%s)\n", sync_errno,
                      std::strerror(sync_errno));
    }
    if (!closed) {
        Serial.printf("[sd] close failed: errno=%d (%s)\n", close_errno,
                      std::strerror(close_errno));
    }
    return synced && closed;
}

bool sd_file_sync(int fd) {
    if (fd < 0) return false;
    if (::fsync(fd) == 0) return true;
    Serial.printf("[sd] fsync failed: errno=%d (%s)\n", errno,
                  std::strerror(errno));
    return false;
}

bool sd_file_size(int fd, uint64_t &size) {
    struct stat status = {};
    if (fd < 0 || ::fstat(fd, &status) != 0 || status.st_size < 0) {
        return false;
    }
    size = static_cast<uint64_t>(status.st_size);
    return true;
}

void sd_file_close(int &fd) {
    if (fd < 0) return;
    const int descriptor = fd;
    fd = -1;
    if (::close(descriptor) != 0) {
        Serial.printf("[sd] close failed: errno=%d (%s)\n", errno,
                      std::strerror(errno));
    }
}
