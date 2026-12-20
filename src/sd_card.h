#pragma once

#include <cstddef>
#include <cstdint>

enum class SdStatus {
    UNINITIALIZED,
    MOUNTED,
    MOUNT_FAILED
};

bool sd_card_mount();
bool sd_card_retry();
void sd_card_unmount();
// The UI's presence probe found the card gone: report it as not mounted
// without stopping the bus (other tasks may still hold open descriptors;
// sd_card_retry() restarts the interface cleanly).
void sd_card_mark_removed();
SdStatus sd_card_status();
const char *sd_card_status_message();
// I/O clock of the current mount (0 when not mounted).
uint32_t sd_card_frequency_hz();

// Arduino SD paths are rooted at '/', while the ESP-IDF VFS mounts the card
// at /sd. These helpers use a raw POSIX descriptor so callers can make and
// check an explicit fsync() durability barrier before verification/rename.
int sd_file_open_for_write(const char *path, bool append = false);
std::size_t sd_file_write(int fd, const uint8_t *data, std::size_t length);
bool sd_file_truncate(const char *path, uint64_t length);
bool sd_file_sync_and_close(int &fd);
// fsync without closing; logs errno on failure.
bool sd_file_sync(int fd);
// Size of an open descriptor as FatFs sees it (includes unsynced appends).
bool sd_file_size(int fd, uint64_t &size);
void sd_file_close(int &fd);
