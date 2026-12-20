#include "wifi_manager.h"

#include "network_store.h"
#include "local_upload_server.h"
#include "system_transition_guard.h"
#include "hande_time.h"
#include <esp_system.h>

#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace {
portMUX_TYPE s_operation_mux = portMUX_INITIALIZER_UNLOCKED;
SystemTransitionGuard s_system_transition;
bool s_playback_active = false;

constexpr uint32_t kStaTotalTimeoutMs = 35000;
constexpr uint32_t kStaAttemptTimeoutMs = 7000;
constexpr uint32_t kWebIdleTimeoutMs = 10UL * 60UL * 1000UL;
constexpr uint32_t kWebMaximumSessionMs = 60UL * 60UL * 1000UL;
constexpr TickType_t kSessionPollTicks = pdMS_TO_TICKS(2);
constexpr BaseType_t kSessionTaskCore = 0;
constexpr UBaseType_t kSessionTaskPriority = 2;
constexpr uint32_t kSessionTaskStackBytes = 16384;
std::atomic<bool> s_request_time{false};
bool s_hotspot_only = false;
char s_web_code[13] = {};

void make_code(char* out) {
    constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    for (size_t i = 0; i < 12; ++i) out[i] = alphabet[esp_random() & 31u];
    out[12] = 0;
}

bool initialized = false;
bool credential_storage_ready = false;
bool credential_storage_failed = false;
SemaphoreHandle_t wifi_api_mutex = nullptr;


std::atomic<bool> s_running{false};
std::atomic<bool> s_stop_requested{false};
std::atomic<uint32_t> s_last_activity_ms{0};
portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
WifiWebMode s_mode = WifiWebMode::OFF;
int32_t s_rssi = 0;
char s_ssid[33] = {};
char s_ip[20] = {};
char s_ap_password[16] = {};
char s_info[192] = "Wi-Fi off. Tap Open Web Manager.";
char s_ip_accessor[20] = {};
char s_ssid_accessor[33] = {};

bool wifi_api_lock(uint32_t timeout_ms) {
    if (!wifi_api_mutex) return false;
    const TickType_t wait_ticks = timeout_ms == 0 ? 0 : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(wifi_api_mutex, wait_ticks) == pdTRUE;
}

void wifi_api_unlock() {
    if (wifi_api_mutex) xSemaphoreGiveRecursive(wifi_api_mutex);
}

void state_set(WifiWebMode mode, const char* info, const char* ssid = "",
               const char* ip = "", int32_t rssi = 0) {
    portENTER_CRITICAL(&s_state_mux);
    s_mode = mode;
    std::strncpy(s_ssid, ssid ? ssid : "", sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';
    std::strncpy(s_ip, ip ? ip : "", sizeof(s_ip) - 1);
    s_ip[sizeof(s_ip) - 1] = '\0';
    s_rssi = rssi;
    std::strncpy(s_info, info ? info : "", sizeof(s_info) - 1);
    s_info[sizeof(s_info) - 1] = '\0';
    portEXIT_CRITICAL(&s_state_mux);
}

void state_set_offline() {
    state_set(WifiWebMode::OFF, "Wi-Fi off. Tap Open Web Manager.");
}

void state_set_error(const char* message) {
    state_set(WifiWebMode::ERROR, message ? message :
              "Web Manager unavailable. Tap to retry.");
}

void copy_state_info(char* out, size_t capacity) {
    if (!out || capacity == 0) return;
    portENTER_CRITICAL(&s_state_mux);
    std::strncpy(out, s_info, capacity - 1);
    out[capacity - 1] = '\0';
    portEXIT_CRITICAL(&s_state_mux);
}

bool read_networks(Preferences& prefs, networks::List& list) {
    if (!prefs.isKey("list")) {
        list.version = 1;
        return true;
    }
    return prefs.getBytesLength("list") == sizeof(list) &&
           prefs.getBytes("list", &list, sizeof(list)) == sizeof(list) &&
           networks::valid(list);
}

// Never let the radio driver save connection details in its default namespace.
bool prepare_read_only_wifi() {
    if (credential_storage_ready) return true;
    if (credential_storage_failed) return false;

    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    if (WiFi.getMode() == WIFI_OFF && !WiFi.mode(WIFI_STA)) {
        Serial.println("[WIFI] Cannot start Wi-Fi safely; staying offline");
        credential_storage_failed = true;
        return false;
    }

    const esp_err_t storage_result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (storage_result != ESP_OK) {
        Serial.printf("[WIFI] Cannot select RAM storage (%d); staying offline\n",
                      static_cast<int>(storage_result));
        credential_storage_failed = true;
        WiFi.disconnect(true, false);
        WiFi.mode(WIFI_OFF);
        return false;
    }
    credential_storage_ready = true;
    return true;
}

bool wait_for_connection(uint32_t timeout_ms) {
    const uint32_t deadline = millis() + timeout_ms;
    while (!s_stop_requested.load(std::memory_order_acquire) &&
           WiFi.status() != WL_CONNECTED &&
           static_cast<int32_t>(deadline - millis()) > 0) {
        delay(250);
    }
    return !s_stop_requested.load(std::memory_order_acquire) &&
           WiFi.status() == WL_CONNECTED;
}

bool try_saved_networks() {
    Preferences prefs;
    networks::List saved{};
    if (!prefs.begin("fm_networks", true)) return false;
    const bool ok = read_networks(prefs, saved);
    prefs.end();
    if (!ok) return false;
    const uint32_t started_ms = millis();
    for (size_t index = 0; index < saved.count; ++index) {
        if (s_stop_requested.load(std::memory_order_acquire)) return false;
        const uint32_t elapsed_ms = millis() - started_ms;
        if (elapsed_ms >= kStaTotalTimeoutMs) break;
        const networks::Entry& credential =
            saved.entries[index];
        WiFi.disconnect(false, false);
        delay(100);
        WiFi.begin(credential.ssid, credential.password);
        const uint32_t remaining_ms = kStaTotalTimeoutMs - elapsed_ms;
        const uint32_t attempt_ms =
            min(kStaAttemptTimeoutMs, remaining_ms);
        if (wait_for_connection(attempt_ms)) {
            const String ip = WiFi.localIP().toString();
            char info[192] = {};
            make_code(s_web_code);
            std::snprintf(info, sizeof(info), "User: frame\nPassword: %s", s_web_code);
            esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
            state_set(WifiWebMode::LAN, info, credential.ssid, ip.c_str(),
                      WiFi.RSSI());
            return true;
        }
    }
    return false;
}

bool start_hotspot() {
    if (s_stop_requested.load(std::memory_order_acquire)) return false;
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_OFF);
    delay(50);
    if (!WiFi.mode(WIFI_AP)) return false;

    char ssid[sizeof(s_ssid)] = {};
    std::snprintf(ssid, sizeof(ssid), "Framini-%04X", unsigned(esp_random() & 0xffffu));
    char ap_password[sizeof(s_ap_password)] = {};
    make_code(ap_password);

    const IPAddress ap_ip(192, 168, 4, 1);
    if (!WiFi.softAPConfig(ap_ip, ap_ip, IPAddress(255, 255, 255, 0)) ||
        !WiFi.softAP(ssid, ap_password, 6, false, 2)) {
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_OFF);
        return false;
    }

    char info[192] = {};
    portENTER_CRITICAL(&s_state_mux);
    std::strncpy(s_ap_password, ap_password, sizeof(s_ap_password) - 1);
    s_ap_password[sizeof(s_ap_password) - 1] = '\0';
    portEXIT_CRITICAL(&s_state_mux);
    std::snprintf(info, sizeof(info),
                  "Hotspot: %s\nhttp://192.168.4.1  Pass: %s",
                  ssid, ap_password);
    state_set(WifiWebMode::HOTSPOT, info, ssid, "192.168.4.1", 0);
    return true;
}

void stop_radio() {
    s_request_time.store(false);
    hande_time_on_wifi_down();
    local_upload_server_stop();
    if (WiFi.getMode() == WIFI_AP) {
        WiFi.softAPdisconnect(true);
    } else {
        WiFi.disconnect(false, false);
    }
    WiFi.mode(WIFI_OFF);
}

void session_task(void*) {
    bool opened = false;
    if (!prepare_read_only_wifi()) {
        state_set_error("Wi-Fi safety check failed. Web Manager is offline.");
    } else if (!s_hotspot_only && try_saved_networks()) {
        opened = true;
    } else if (!s_stop_requested.load(std::memory_order_acquire)) {
        opened = start_hotspot();
    }

    if (opened && !s_stop_requested.load(std::memory_order_acquire) &&
        local_upload_server_begin()) {

        s_last_activity_ms.store(millis(), std::memory_order_release);
        const uint32_t session_started = millis();
        while (!s_stop_requested.load(std::memory_order_acquire)) {
            const uint32_t last = s_last_activity_ms.load(std::memory_order_acquire);
            const uint32_t now = millis();
            const uint32_t idle_ms = now - last;
            if (idle_ms >= kWebIdleTimeoutMs ||
                now - session_started >= kWebMaximumSessionMs) {
                Serial.println("[WIFI] Web Manager session timed out");
                break;
            }
            if (wifi_web_mode() == WifiWebMode::LAN && WiFi.status() != WL_CONNECTED) {
                state_set_error("Network disconnected. Reopen Web Manager.");
                break;
            }
            if (s_request_time.exchange(false) && wifi_web_mode() == WifiWebMode::LAN)
                hande_time_on_wifi_up();
            local_upload_server_handle_client();
            vTaskDelay(kSessionPollTicks);
        }
    } else if (!s_stop_requested.load(std::memory_order_acquire)) {
        // Keep an earlier, more specific reason (the Wi-Fi safety check).
        if (wifi_web_mode() != WifiWebMode::ERROR) {
            state_set_error("Web Manager could not start. Tap to retry.");
        }
        vTaskDelay(pdMS_TO_TICKS(1500));
    }

    stop_radio();
    credential_storage_ready = credential_storage_failed = false;
    memset(s_web_code, 0, sizeof(s_web_code));
    portENTER_CRITICAL(&s_state_mux);
    memset(s_ap_password, 0, sizeof(s_ap_password));
    portEXIT_CRITICAL(&s_state_mux);
    // A failed start stays in ERROR (its message says why) until the next wifi_web_open().
    const bool failed = wifi_web_mode() == WifiWebMode::ERROR;
    if (!failed) state_set_offline();
    s_running = false;
    vTaskDelete(nullptr);
}

}  // namespace

bool wifi_begin() {
    if (!wifi_api_mutex) wifi_api_mutex = xSemaphoreCreateRecursiveMutex();
    if (!wifi_api_mutex) {
        Serial.println("[WIFI] Cannot create WiFi API mutex; staying offline");
        return false;
    }
    if (!wifi_api_lock(0)) return false;
    if (!initialized) {
        initialized = true;
        WiFi.persistent(false);
        WiFi.setAutoReconnect(false);
        WiFi.mode(WIFI_OFF);
    }
    wifi_api_unlock();
    state_set_offline();
    Serial.println("[WIFI] Radio off until Web Manager is opened by the user");
    return true;
}

void wifi_sync_internet_time() {
    if (wifi_web_mode() == WifiWebMode::LAN) s_request_time.store(true);
}

// Called only from the private hotspot's HTTP handler, on the Wi-Fi task.
bool wifi_forget_all() {
    if (wifi_web_mode() != WifiWebMode::HOTSPOT) return false;
    Preferences prefs;
    if (!prefs.begin("fm_networks", false)) return false;
    const bool ok = !prefs.isKey("list") || prefs.remove("list");
    prefs.end();
    return ok;
}

bool wifi_edit_network(const char* name, const char* pass, bool remove) {
    if (wifi_web_mode() != WifiWebMode::HOTSPOT) return false;
    Preferences prefs;
    networks::List list{};
    if (!prefs.begin("fm_networks", false)) return false;
    const bool ok = read_networks(prefs, list) && networks::edit(list, name, pass, remove) &&
                    prefs.putBytes("list", &list, sizeof(list)) == sizeof(list);
    prefs.end();
    return ok;
}

// Read only by the web task between server start and stop.
const char* wifi_session_code() { return s_web_code; }

bool wifi_web_open(bool hotspot_only) {
    const WifiWebMode mode = wifi_web_mode();
    if (mode == WifiWebMode::STARTING || mode == WifiWebMode::LAN ||
        mode == WifiWebMode::HOTSPOT) {
        wifi_web_note_activity();
        return true;
    }
    if (s_running.exchange(true)) return false;

    s_stop_requested.store(false, std::memory_order_release);
    s_last_activity_ms.store(millis(), std::memory_order_release);
    state_set(WifiWebMode::STARTING, hotspot_only ? "Starting private hotspot..." :
              "Connecting to saved Wi-Fi...\nIf unavailable, hotspot will start.");
    s_hotspot_only = hotspot_only;
    const BaseType_t created = xTaskCreatePinnedToCore(
        session_task, "framini_net", kSessionTaskStackBytes, nullptr,
        kSessionTaskPriority, nullptr, kSessionTaskCore);
    if (created != pdPASS) {
        s_running = false;
        state_set_error("Web Manager could not start. Tap to retry.");
        return false;
    }
    return true;
}

void wifi_web_close() {
    const WifiWebMode mode = wifi_web_mode();
    if (mode == WifiWebMode::OFF || mode == WifiWebMode::ERROR) return;
    state_set(WifiWebMode::STOPPING, "Closing Web Manager...");
    s_stop_requested.store(true, std::memory_order_release);
}

bool wifi_web_is_active() {
    const WifiWebMode mode = wifi_web_mode();
    return mode == WifiWebMode::STARTING || mode == WifiWebMode::LAN ||
           mode == WifiWebMode::HOTSPOT || mode == WifiWebMode::STOPPING;
}

WifiWebMode wifi_web_mode() {
    portENTER_CRITICAL(&s_state_mux);
    const WifiWebMode mode = s_mode;
    portEXIT_CRITICAL(&s_state_mux);
    return mode;
}

void wifi_web_note_activity() {
    if (wifi_web_is_active()) {
        s_last_activity_ms.store(millis(), std::memory_order_release);
    }
}

bool wifi_web_get_info(char* out, size_t capacity) {
    if (!out || capacity == 0) return false;
    copy_state_info(out, capacity);
    return true;
}

bool wifi_web_get_qr_payload(char* out, size_t capacity) {
    if (!out || capacity == 0) return false;

    char mode_ssid[sizeof(s_ssid)] = {};
    char mode_ip[sizeof(s_ip)] = {};
    char mode_password[sizeof(s_ap_password)] = {};
    WifiWebMode mode;
    portENTER_CRITICAL(&s_state_mux);
    mode = s_mode;
    std::strncpy(mode_ssid, s_ssid, sizeof(mode_ssid) - 1);
    std::strncpy(mode_ip, s_ip, sizeof(mode_ip) - 1);
    std::strncpy(mode_password, s_ap_password, sizeof(mode_password) - 1);
    portEXIT_CRITICAL(&s_state_mux);

    int written = 0;
    if (mode == WifiWebMode::LAN && mode_ip[0] != '\0') {
        written = std::snprintf(out, capacity, "http://%s", mode_ip);
    } else if (mode == WifiWebMode::HOTSPOT && mode_ssid[0] != '\0' &&
               mode_password[0] != '\0') {
        // Wi-Fi QR format (RFC 7468-style payload used by iOS/Android).
        written = std::snprintf(out, capacity,
                                "WIFI:T:WPA;S:%s;P:%s;;",
                                mode_ssid, mode_password);
    } else {
        out[0] = '\0';
        return false;
    }
    if (written < 0 || static_cast<size_t>(written) >= capacity) {
        out[0] = '\0';
        return false;
    }
    return true;
}

bool wifi_is_connected() {
    const WifiWebMode mode = wifi_web_mode();
    return mode == WifiWebMode::LAN || mode == WifiWebMode::HOTSPOT;
}

// Each web request owns its snapshot. Only the UI uses the static accessor.
void wifi_copy_ip(char* out, size_t capacity) {
    if (!out || !capacity) return;
    portENTER_CRITICAL(&s_state_mux);
    std::strncpy(out, s_ip, capacity - 1);
    out[capacity - 1] = 0;
    portEXIT_CRITICAL(&s_state_mux);
}

const char* wifi_get_ip() {
    wifi_copy_ip(s_ip_accessor, sizeof(s_ip_accessor));
    return s_ip_accessor;
}

const char* wifi_get_ssid() {
    portENTER_CRITICAL(&s_state_mux);
    std::strncpy(s_ssid_accessor, s_ssid, sizeof(s_ssid_accessor) - 1);
    s_ssid_accessor[sizeof(s_ssid_accessor) - 1] = '\0';
    portEXIT_CRITICAL(&s_state_mux);
    return s_ssid_accessor;
}

int32_t wifi_get_rssi() {
    portENTER_CRITICAL(&s_state_mux);
    const int32_t rssi = s_rssi;
    portEXIT_CRITICAL(&s_state_mux);
    return rssi;
}

const char *wifi_get_mdns_hostname() { return "framini"; }

// One owner task services HTTP independently of the video loop.
bool wifi_playback_begin() {
    portENTER_CRITICAL(&s_operation_mux);
    const bool ok = !s_system_transition.transitioning && !s_playback_active;
    if (ok) s_playback_active = true;
    portEXIT_CRITICAL(&s_operation_mux);
    return ok;
}
void wifi_playback_end() {
    portENTER_CRITICAL(&s_operation_mux);
    s_playback_active = false;
    portEXIT_CRITICAL(&s_operation_mux);
}
bool wifi_system_transition_is_busy() {
    portENTER_CRITICAL(&s_operation_mux);
    bool busy = s_system_transition.http_active || s_system_transition.transitioning;
    portEXIT_CRITICAL(&s_operation_mux);
    return busy;
}
bool wifi_system_transition_begin() {
    portENTER_CRITICAL(&s_operation_mux);
    const bool accepted = s_system_transition.begin(false);
    portEXIT_CRITICAL(&s_operation_mux);
    return accepted;
}
void wifi_system_transition_end() {
    portENTER_CRITICAL(&s_operation_mux);
    s_system_transition.end();
    portEXIT_CRITICAL(&s_operation_mux);
}

bool wifi_local_http_begin() {
    portENTER_CRITICAL(&s_operation_mux);
    const bool accepted = s_system_transition.enter_http();
    portEXIT_CRITICAL(&s_operation_mux);
    return accepted;
}

void wifi_local_http_end() {
    portENTER_CRITICAL(&s_operation_mux);
    s_system_transition.leave_http();
    portEXIT_CRITICAL(&s_operation_mux);
}

