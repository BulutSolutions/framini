#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// The status screens drawn and hit-tested by hand. Settings is the shared Settings screen
// (framini_settings.h).
enum class MenuPage {
    PLAYBACK_ERROR,
    VIDEO_UPLOAD,
};

enum class MenuAction {
    NONE,
    RETURN_TO_LIBRARY,
    DISMISS_UPLOAD,
};

struct MenuHit {
    MenuAction action;
    uint32_t value;
};

void menu_ui_show_boot(const char *status);
void menu_ui_show_now_playing(const std::string &path);
void menu_ui_show_playback_error(const std::string &path, const char *reason);
void menu_ui_show_video_upload(const char *filename, uint64_t received_bytes,
                               uint64_t total_bytes);
MenuHit menu_ui_hit_test(MenuPage page, int16_t x, int16_t y);
