#pragma once

#include <Arduino.h>

// Initialize the manager with the radio off. The Web Manager remains closed
// until wifi_web_open() is requested by the user.
bool wifi_begin();

enum class WifiWebMode : uint8_t {
    OFF = 0,
    STARTING,
    LAN,
    HOTSPOT,
    STOPPING,
    ERROR,
};

// Open/close one user-requested Web Manager session. Opening first tries the
// saved networks, then falls back to a local hotspot. These calls
// are non-blocking; connection work runs in the Wi-Fi owner task.
bool wifi_web_open(bool hotspot_only = false);
bool wifi_forget_all();
void wifi_sync_internet_time();
bool wifi_edit_network(const char* name, const char* pass, bool remove);
const char* wifi_session_code();
void wifi_web_close();
bool wifi_web_is_active();
WifiWebMode wifi_web_mode();
void wifi_web_note_activity();

// Human-readable connection instructions for the device menu.
bool wifi_web_get_info(char* out, size_t capacity);

// QR payload for the current session. On LAN this is the local Web Manager
// URL; in hotspot mode it is a standard Wi-Fi QR payload so a phone can join
// the temporary network without typing the password. Returns false while the
// session is still connecting or already closed.
bool wifi_web_get_qr_payload(char* out, size_t capacity);

// True while the active Web Manager session has a usable IP address.
bool wifi_is_connected();

// Current Web Manager address, or "" when offline.
const char* wifi_get_ip();

// Current LAN SSID or fallback hotspot name, or "" when offline.
const char* wifi_get_ssid();

// Current RSSI in dBm for LAN mode, or 0 when unavailable.
int32_t wifi_get_rssi();

void wifi_copy_ip(char* out, size_t capacity);

const char *wifi_get_mdns_hostname();
bool wifi_playback_begin();
void wifi_playback_end();
bool wifi_system_transition_is_busy();
bool wifi_system_transition_begin();
void wifi_system_transition_end();
bool wifi_local_http_begin();
void wifi_local_http_end();
