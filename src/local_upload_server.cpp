#include "local_upload_server.h"

#include "app.h"
#include "app_preferences.h"
#include "config.h"
#include "embedded_web_shell.h"
#include "file_catalog.h"
#include "sd_card.h"
#include "sd_mutex.h"
#include "upload_block_buffer.h"
#include "version.h"
#include "wifi_manager.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <SD.h>
#include <WebServer.h>
#include <WiFi.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_system.h>
#include <lwip/sockets.h>
#include <mbedtls/sha256.h>
#include <atomic>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {
struct VideoEntry {
    std::string filename;
    uint64_t size;
};

struct UploadState {
    int output_fd = -1;
    mbedtls_sha256_context sha;
    bool file_seen = false;
    bool active = false;
    bool sd_locked = false;
    bool sha_initialized = false;
    bool failed = false;
    bool aborted = false;
    bool committed = false;
    bool ui_announced = false;
    uint32_t ui_generation = 0;
    uint32_t ui_published_ms = 0;
    uint64_t written = 0;
    uint64_t max_video_bytes = 0;
    char final_path[sizeof(VIDEO_DIRECTORY) +
                    VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 2] = {};
    char partial_path[sizeof(final_path) + sizeof(".part")] = {};
    char filename[VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 1] = {};
    char error[128] = {};
};

struct VideoUploadSession {
    bool active = false;
    bool complete = false;
    bool cancelled = false;
    uint32_t last_activity_ms = 0;
    uint64_t expected_bytes = 0;
    uint64_t committed_offset = 0;
    char id[LOCAL_VIDEO_UPLOAD_SESSION_ID_HEX_LENGTH + 1] = {};
    char filename[VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 1] = {};
    char expected_sha256[65] = {};
    char final_path[sizeof(VIDEO_DIRECTORY) +
                    VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 2] = {};
    char partial_path[sizeof(final_path) + sizeof(".part")] = {};
};

struct VideoChunkState {
    bool active = false;
    bool sd_locked = false;
    bool failed = false;
    bool complete = false;
    uint64_t requested_offset = 0;
    uint64_t expected_bytes = 0;
    uint64_t written = 0;
    uint64_t durable_offset = 0;
    // Body bytes read from the socket for this request (incl. drained ones).
    uint64_t body_consumed = 0;
    int response_status = 400;
    char error[128] = {};
    // Per-chunk timing for the "accepted" log line.
    int64_t started_us = 0;
    int64_t recv_us = 0;
    int64_t sd_us = 0;
    int64_t hash_us = 0;
    int64_t max_write_us = 0;
    uint32_t slow_writes = 0;
};

// Session-lifetime I/O resources of the chunked video upload (see the
// "Video upload session I/O" section below).
struct VideoSessionIo {
    int fd = -1;
    uint8_t *block = nullptr;
    UploadBlockBuffer buffer;
    mbedtls_sha256_context sha;
    mbedtls_sha256_context chunk_sha;
    bool sha_initialized = false;
    bool sha_valid = false;
    bool chunk_sha_initialized = false;
    uint64_t synced_offset = 0;
    uint32_t started_ms = 0;
    bool wifi_sleep_overridden = false;
    wifi_ps_type_t saved_wifi_sleep = WIFI_PS_NONE;
};

class LocalWebServer : public WebServer {
public:
    explicit LocalWebServer(uint16_t port) : WebServer(port) {}

    // Stream (readBytes) and socket timeout of the request being handled.
    // WebServer leaves the 1 s Stream default in place while it reads a raw
    // body, which aborts an upload chunk on any short Wi-Fi stall.
    void set_client_timeout_ms(uint32_t timeout_ms) {
        _currentClient.setTimeout((timeout_ms + 999U) / 1000U);
    }

};

std::unique_ptr<LocalWebServer> s_server;
bool s_started = false;
UploadState s_upload;
VideoUploadSession s_video_session;
VideoChunkState s_video_chunk;
VideoSessionIo s_video_io;
esp_timer_handle_t s_upload_watchdog = nullptr;
std::atomic<bool> s_upload_watchdog_armed{false};
std::atomic<bool> s_upload_watchdog_expired{false};
uint32_t s_upload_ui_generation = 0;

// Chunk requests normally arrive seconds apart. Two minutes is deliberately
// generous for browser scheduling and weak Wi-Fi, while still ensuring an
// abandoned session cannot block every other upload indefinitely.
constexpr uint32_t kVideoUploadSessionIdleTimeoutMs = 120000U;

void upload_watchdog_callback(void *) {
    if (!s_upload_watchdog_armed.exchange(false,
                                          std::memory_order_acq_rel)) {
        return;
    }
    s_upload_watchdog_expired.store(true, std::memory_order_release);
    // The multipart parser waits forever when a connected peer sends no more
    // bytes. Closing the socket makes it emit UPLOAD_FILE_ABORTED on the owner
    // task, where the file and mutex can be cleaned up safely.
    if (s_server) s_server->client().stop();
}

bool arm_upload_watchdog(uint32_t timeout_ms) {
    if (s_upload_watchdog == nullptr) {
        esp_timer_create_args_t arguments = {};
        arguments.callback = upload_watchdog_callback;
        arguments.name = "local_upload";
        if (esp_timer_create(&arguments, &s_upload_watchdog) != ESP_OK) {
            return false;
        }
    }
    s_upload_watchdog_expired.store(false, std::memory_order_release);
    s_upload_watchdog_armed.store(true, std::memory_order_release);
    if (esp_timer_start_once(
            s_upload_watchdog,
            static_cast<uint64_t>(timeout_ms) * 1000ULL) !=
        ESP_OK) {
        s_upload_watchdog_armed.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

bool reset_video_upload_idle_watchdog() {
    if (s_upload_watchdog == nullptr ||
        !s_upload_watchdog_armed.load(std::memory_order_acquire)) {
        return false;
    }
    // This ESP-IDF version has no esp_timer_restart(), so reset the one-shot
    // timer explicitly. A successful stop guarantees its callback is no
    // longer pending; recheck the atomic in case expiry won the race first.
    if (esp_timer_stop(s_upload_watchdog) != ESP_OK ||
        !s_upload_watchdog_armed.load(std::memory_order_acquire)) {
        return false;
    }
    if (esp_timer_start_once(
            s_upload_watchdog,
            static_cast<uint64_t>(LOCAL_UPLOAD_IDLE_TIMEOUT_MS) * 1000ULL) !=
        ESP_OK) {
        s_upload_watchdog_armed.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

bool pause_video_upload_idle_watchdog() {
    if (s_upload_watchdog == nullptr ||
        !s_upload_watchdog_armed.load(std::memory_order_acquire)) {
        return false;
    }
    // Keep the logical watchdog armed while stopping its clock. A successful
    // stop guarantees the callback is no longer pending; the atomic recheck
    // catches an expiry that won the race immediately before the stop.
    return esp_timer_stop(s_upload_watchdog) == ESP_OK &&
           s_upload_watchdog_armed.load(std::memory_order_acquire);
}

bool resume_video_upload_idle_watchdog() {
    if (s_upload_watchdog == nullptr ||
        !s_upload_watchdog_armed.load(std::memory_order_acquire)) {
        return false;
    }
    if (esp_timer_start_once(
            s_upload_watchdog,
            static_cast<uint64_t>(LOCAL_UPLOAD_IDLE_TIMEOUT_MS) * 1000ULL) !=
        ESP_OK) {
        s_upload_watchdog_armed.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void disarm_upload_watchdog() {
    s_upload_watchdog_armed.store(false, std::memory_order_release);
    if (s_upload_watchdog != nullptr) esp_timer_stop(s_upload_watchdog);
}

void copy_text(char *destination, std::size_t capacity, const char *source) {
    if (capacity == 0) return;
    std::strncpy(destination, source == nullptr ? "" : source, capacity - 1);
    destination[capacity - 1] = '\0';
}

uint32_t next_upload_ui_generation() {
    ++s_upload_ui_generation;
    if (s_upload_ui_generation == 0) ++s_upload_ui_generation;
    return s_upload_ui_generation;
}

bool publish_upload_ui(const char *filename, uint64_t received_bytes,
                       uint64_t total_bytes, uint32_t generation,
                       bool active, bool complete, bool notify) {
    AppUploadSnapshot snapshot{};
    snapshot.active = active;
    snapshot.complete = complete;
    snapshot.generation = generation;
    snapshot.received_bytes = received_bytes;
    snapshot.total_bytes = total_bytes;
    copy_text(snapshot.filename, sizeof(snapshot.filename), filename);
    const bool queued = app_upload_publish_snapshot(snapshot, notify);
    if (notify && !queued) {
        Serial.println(
            "[video-upload] UI lifecycle queue full; snapshot remains published");
    }
    return queued;
}

void publish_video_session_ui(bool active, bool complete, bool notify) {
    publish_upload_ui(s_video_session.filename,
                      s_video_session.committed_offset,
                      s_video_session.expected_bytes,
                      s_upload_ui_generation, active, complete, notify);
}

bool constant_time_equal(const uint8_t *left, const uint8_t *right,
                         std::size_t length) {
    uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference |= left[i] ^ right[i];
    }
    return difference == 0;
}

void send_json(int status, const String &body) {
    s_server->sendHeader("Cache-Control", "no-store");
    s_server->send(status, "application/json", body);
}

void send_error(int status, const char *message) {
    JsonDocument document;
    document["success"] = false;
    document["error"] = message == nullptr ? "Request failed" : message;
    String body;
    serializeJson(document, body);
    send_json(status, body);
}

bool valid_video_filename(const char *filename) {
    if (filename == nullptr) return false;
    const std::size_t length = std::strlen(filename);
    if (length > VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH) {
        return false;
    }
    const MediaType media_type = file_catalog_media_type(filename);
    if (media_type == MediaType::UNSUPPORTED) {
        return false;
    }
    const std::size_t extension_length =
        media_type == MediaType::VIDEO ? 4U :
        (length >= 5 && filename[length - 5] == '.' ? 5U : 4U);
    if (length <= extension_length) return false;
    for (std::size_t i = 0; i < length - extension_length; ++i) {
        const unsigned char value =
            static_cast<unsigned char>(filename[i]);
        if (!std::isalnum(value) && value != '-' && value != '_') {
            return false;
        }
    }
    return true;
}

bool valid_sha256_hex(const char *hash) {
    if (hash == nullptr || std::strlen(hash) != 64) return false;
    for (std::size_t i = 0; i < 64; ++i) {
        if (!std::isxdigit(static_cast<unsigned char>(hash[i]))) return false;
    }
    return true;
}

bool parse_decimal_uint64(const String &value, uint64_t &result) {
    if (value.length() == 0) return false;
    uint64_t parsed = 0;
    for (unsigned int i = 0; i < value.length(); ++i) {
        const char character = value.charAt(i);
        if (character < '0' || character > '9') return false;
        const uint8_t digit = static_cast<uint8_t>(character - '0');
        if (parsed > (UINT64_MAX - digit) / 10U) return false;
        parsed = parsed * 10U + digit;
    }
    result = parsed;
    return true;
}

void bytes_to_hex(const uint8_t *bytes, std::size_t length,
                  char *output, std::size_t capacity) {
    if (capacity < length * 2 + 1) return;
    static constexpr char kHex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < length; ++i) {
        output[i * 2] = kHex[bytes[i] >> 4];
        output[i * 2 + 1] = kHex[bytes[i] & 0x0f];
    }
    output[length * 2] = '\0';
}

bool sha256_hex_equal(const char *left, const char *right) {
    if (!valid_sha256_hex(left) || !valid_sha256_hex(right)) return false;
    unsigned char difference = 0;
    for (std::size_t i = 0; i < 64; ++i) {
        difference |= static_cast<unsigned char>(
            std::tolower(static_cast<unsigned char>(left[i])) ^
            std::tolower(static_cast<unsigned char>(right[i])));
    }
    return difference == 0;
}

bool remove_sd_file(const char *path, const char *kind) {
    if (path == nullptr || path[0] == '\0') return true;
    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        Serial.println("[local-server] SD lock timeout removing file");
        return false;
    }
    if (!SD.exists(path)) {
        sd_mutex_unlock();
        return true;
    }
    const bool removed = SD.remove(path);
    const bool still_exists = SD.exists(path);
    sd_mutex_unlock();
    if (still_exists) {
        Serial.println("[local-server] file removal failed");
        return false;
    }
    return true;
}

// ---- Checked atomic JSON replacement transaction ---------------------------
//
// This Arduino FS implementation calls ESP-IDF FatFS f_rename under the
// hood, and f_rename returns FR_EXIST instead of replacing an existing
// destination object. A live JSON file therefore can never be renamed over
// directly; replacing it is a same-directory three-step transaction:
//
//   1. serialize to "<path>.part", account for every byte, fsync, close
//   2. move the existing "<path>" to "<path>.bak" (destination absent)
//   3. move "<path>.part" onto the now-absent "<path>", then remove ".bak"
//
// Every step runs while the SD mutex is held, and any interrupted sequence
// is resolved by recover_sd_json_transaction(). Transaction paths are built
// with explicit length checks; nothing is silently truncated.
constexpr std::size_t kSdJsonBasePathMax = 128;
// ".part" is the longest transaction suffix (".bak" is one character
// shorter), so sizing the buffer against it covers every participant.
constexpr std::size_t kSdJsonTxPathCapacity =
    kSdJsonBasePathMax + sizeof(".part");

// Builds "<path><suffix>" (for example "<path>.part"). Fails closed on any
// combination that would not fit, so a truncated prefix can never address
// the wrong file.
bool build_sd_json_tx_path(char *output, std::size_t capacity,
                           const char *path, const char *suffix) {
    if (output == nullptr || path == nullptr || suffix == nullptr) {
        return false;
    }
    const std::size_t path_length = std::strlen(path);
    const std::size_t suffix_length = std::strlen(suffix);
    if (path[0] != '/' || path_length == 0 || path_length >= capacity ||
        suffix_length + 1 > capacity - path_length) {
        return false;
    }
    std::memcpy(output, path, path_length);
    std::memcpy(output + path_length, suffix, suffix_length + 1);
    return true;
}

// Resolves an interrupted atomic JSON replacement transaction for `path`.
// Caller MUST hold the SD mutex.
//  - "<path>.part" and "<path>.bak" both absent : no-op.
//  - "<path>" exists                            : the final file wins; stale
//    artifacts are removed because whatever wrote them was superseded or
//    never acknowledged.
//  - "<path>" absent, "<path>.bak" exists       : the commit rename never
//    landed; restore the backup as final and discard the part file. If the
//    restore fails the backup is left intact for a later recovery.
//  - only "<path>.part"                         : discard it; no success was
//    ever acknowledged for that payload.
bool recover_sd_json_transaction(const char *path) {
    if (path == nullptr || path[0] != '/') {
        Serial.println("[local-server] invalid transaction recovery");
        return false;
    }
    char part_path[kSdJsonTxPathCapacity];
    char bak_path[kSdJsonTxPathCapacity];
    if (!build_sd_json_tx_path(part_path, sizeof(part_path), path, ".part") ||
        !build_sd_json_tx_path(bak_path, sizeof(bak_path), path, ".bak")) {
        Serial.println("[local-server] transaction paths too long");
        return false;
    }

    const bool final_exists = SD.exists(path);
    const bool part_exists = SD.exists(part_path);
    const bool bak_exists = SD.exists(bak_path);
    if (!part_exists && !bak_exists) return true;

    if (final_exists) {
        if (part_exists && !SD.remove(part_path)) {
            Serial.println("[local-server] cannot clean stale file");
            return false;
        }
        if (bak_exists && !SD.remove(bak_path)) {
            Serial.println("[local-server] cannot clean stale file");
            return false;
        }
        return true;
    }
    if (bak_exists) {
        if (!SD.rename(bak_path, path)) {
            Serial.println("[local-server] cannot restore backup");
            return false;
        }
        Serial.println("[local-server] restored backup");
        if (part_exists && !SD.remove(part_path)) {
            Serial.println("[local-server] cannot clean stale file");
            return false;
        }
        return true;
    }
    if (!SD.remove(part_path)) {
        Serial.println("[local-server] cannot discard stale file");
        return false;
    }
    return true;
}

// Atomically replaces `path` with the serialization of `document`. The caller
// MUST already hold the SD mutex and keep holding it until this returns, so a
// collection read-modify-write plus replacement is one transaction.
//
// Interrupted prior transactions for `path` are recovered first. FatFS
// refuses to rename onto an existing destination (FR_EXIST), so an existing
// final file is moved to "<path>.bak" before the commit rename; on commit
// failure the backup is restored, and if restoration itself fails the backup
// stays in place and failure is reported so a later recovery can finish the
// job. Success is never claimed unless the new payload truly landed at
// `path`. Heap String payload is acceptable here: low-frequency API boundary
// where exact byte accounting matters more than allocation.
bool replace_sd_json_atomically(const char *path,
                                const JsonDocument &document) {
    do {
        if (path == nullptr || path[0] != '/') break;
        char part_path[kSdJsonTxPathCapacity];
        char bak_path[kSdJsonTxPathCapacity];
        if (!build_sd_json_tx_path(part_path, sizeof(part_path), path,
                                   ".part") ||
            !build_sd_json_tx_path(bak_path, sizeof(bak_path), path,
                                   ".bak")) {
            Serial.println("[local-server] transaction paths too long");
            return false;
        }

        String body;
        const std::size_t serialized = serializeJson(document, body);
        // serializeJson can also return 0 for legitimately empty payloads;
        // collections are always non-empty objects/arrays here, so treat a
        // length mismatch or zero as serialization failure.
        if (serialized == 0 || serialized != body.length()) break;

        // Resolve leftovers of any interrupted earlier transaction before
        // touching anything else.
        if (!recover_sd_json_transaction(path)) return false;

        int fd = sd_file_open_for_write(part_path);
        if (fd < 0) {
            Serial.println("[local-server] open failed");
            return false;
        }

        bool wrote_all = true;
        const uint8_t *data =
            reinterpret_cast<const uint8_t *>(body.c_str());
        std::size_t total_written = 0;
        while (total_written < serialized) {
            const std::size_t written = sd_file_write(
                fd, data + total_written, serialized - total_written);
            if (written == 0) {
                wrote_all = false;
                break;
            }
            total_written += written;
        }

        // sd_file_sync_and_close consumes the descriptor in every case, so
        // the file never leaks even when fsync fails.
        const bool synced_and_closed = sd_file_sync_and_close(fd);

        // After fsync/close the descriptor is gone, so confirm what reached
        // storage by inspecting the durable file itself.
        bool size_verified = false;
        if (wrote_all && synced_and_closed) {
            File staged = SD.open(part_path, FILE_READ);
            if (staged) {
                size_verified = staged.size() == serialized;
                staged.close();
            }
        }

        if (!wrote_all || !synced_and_closed || !size_verified) {
            Serial.println("[local-server] transaction write failed");
            SD.remove(part_path);
            return false;
        }

        // Recovery above must have removed or resolved any stale backup;
        // treat a surviving one as an anomaly rather than risk the last
        // valid data.
        if (SD.exists(bak_path)) {
            Serial.println("[local-server] unexpected backup");
            SD.remove(part_path);
            return false;
        }

        const bool had_final = SD.exists(path);
        if (had_final && !SD.rename(path, bak_path)) {
            Serial.println("[local-server] cannot create backup");
            SD.remove(part_path);
            return false;
        }

        if (!SD.rename(part_path, path)) {
            Serial.println("[local-server] commit failed");
            if (had_final) {
                if (SD.rename(bak_path, path)) {
                    Serial.println("[local-server] restored previous file");
                } else {
                    Serial.println("[local-server] could not restore backup");
                }
            }
            SD.remove(part_path);
            return false;
        }

        if (had_final && !SD.remove(bak_path)) {
            // The commit succeeded, so the leftover backup is inert: future
            // recoveries treat the final file as authoritative. Log it for
            // cleanup instead of failing the completed request.
            Serial.println("[local-server] committed, backup cleanup pending");
        }
        return true;
    } while (false);
    Serial.println("[local-server] invalid atomic write request");
    return false;
}

// Discovers interrupted transaction artifacts ("<name>.json.part" and
// "<name>.json.bak") stored next to playlist files, closes the directory
// scan, and only then recovers each corresponding "<name>.json". Caller MUST
// hold the SD mutex. Low-frequency API-boundary allocations are permitted
// here; rendering and decoder paths are unaffected.
bool discover_playlist_transaction_artifacts() {
    if (!SD.exists(PLAYLIST_DIRECTORY)) return true;
    File dir = SD.open(PLAYLIST_DIRECTORY);
    if (!dir || !dir.isDirectory()) {
        Serial.println("[local-server] cannot open transaction file");
        return false;
    }
    std::vector<String> artifact_bases;
    File file = dir.openNextFile();
    while (file) {
        if (!file.isDirectory()) {
            const String fname = file.name();
            if (fname.endsWith(".json.part")) {
                artifact_bases.push_back(
                    fname.substring(0, fname.length() - 10));
            } else if (fname.endsWith(".json.bak")) {
                artifact_bases.push_back(
                    fname.substring(0, fname.length() - 9));
            }
        }
        file.close();
        file = dir.openNextFile();
    }
    dir.close();

    for (const String &base : artifact_bases) {
        char target[kSdJsonBasePathMax];
        const int written = std::snprintf(target, sizeof(target), "%s/%s.json",
                                          PLAYLIST_DIRECTORY, base.c_str());
        if (written < 0 ||
            static_cast<std::size_t>(written) >= sizeof(target)) {
            Serial.println("[local-server] playlist path exceeds limit");
            return false;
        }
        if (!recover_sd_json_transaction(target)) return false;
    }
    return true;
}

void release_upload_resources() {
    disarm_upload_watchdog();
    if (s_upload.sd_locked) {
        sd_file_close(s_upload.output_fd);
        sd_mutex_unlock();
        s_upload.sd_locked = false;
    }
    if (s_upload.sha_initialized) {
        mbedtls_sha256_free(&s_upload.sha);
        s_upload.sha_initialized = false;
    }
    s_upload.active = false;
}

void upload_fail(const char *message) {
    if (!s_upload.failed) {
        copy_text(s_upload.error, sizeof(s_upload.error), message);
        Serial.println("[local-upload] operation failed");
    }
    s_upload.failed = true;
    release_upload_resources();
    remove_sd_file(s_upload.partial_path, "partial upload");
    if (s_upload.ui_announced) {
        publish_upload_ui(s_upload.filename,
                          s_upload.written, 0, s_upload.ui_generation,
                          false, false, true);
        s_upload.ui_announced = false;
    }
}

void reset_upload_state() {
    if (s_upload.ui_announced) {
        publish_upload_ui(s_upload.filename, s_upload.written, 0,
                          s_upload.ui_generation, false, false, true);
        s_upload.ui_announced = false;
    }
    release_upload_resources();
    s_upload = UploadState{};
    s_upload_watchdog_expired.store(false, std::memory_order_release);
}

bool valid_mutating_request_host() {
    char ip[20] = {};
    wifi_copy_ip(ip, sizeof(ip));
    String host = s_server->hostHeader();
    if (host.endsWith(":80")) host.remove(host.length()-3);
    return (ip[0] && host == ip) ||
           (wifi_web_mode() == WifiWebMode::LAN && host.equalsIgnoreCase("framini.local"));
}

bool valid_mutating_request_origin() {
    const String origin = s_server->header("Origin");
    return s_server->header("Sec-Fetch-Site") != "cross-site" &&
           (origin.isEmpty() || origin.equalsIgnoreCase(String("http://") + s_server->hostHeader()));
}

bool require_allowed_host() {
    if (!valid_mutating_request_host() || !valid_mutating_request_origin()) {
        send_error(403, "Use the address shown on Framini");
        return false;
    }
    return true;
}

bool begin_settings_mutation(JsonDocument &document) {
    if (!valid_mutating_request_host()) {
        send_error(403, "Host header is not allowed");
        return false;
    }
    if (!valid_mutating_request_origin()) {
        send_error(403, "Origin header is not allowed");
        return false;
    }
    if (!s_server->header("Content-Type").equalsIgnoreCase(
            "application/json")) {
        send_error(400, "Content-Type must be application/json");
        return false;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A small JSON request body is required");
        return false;
    }
    const DeserializationError error =
        deserializeJson(document, s_server->arg("plain"));
    if (error || !document.is<JsonObject>()) {
        send_error(400, "Request body must be a JSON object");
        return false;
    }
    return true;
}

void enqueue_setting(const AppSettingsCommand &command) {
    if (!app_settings_enqueue(command)) {
        send_error(503, "settings busy, try again");
        return;
    }
    send_json(200, "{\"success\":true,\"queued\":true}");
}

bool enqueue_catalog_refresh() {
    if (app_settings_enqueue(
            {AppSettingId::CATALOG_REFRESH, 0, false})) {
        return true;
    }
    send_error(503, "catalog refresh busy, try again");
    return false;
}

const char *play_mode_api_name(PlayMode mode) {
    switch (mode) {
        case PlayMode::SEQUENTIAL: return "sequential";
        case PlayMode::SHUFFLE: return "shuffle";
        case PlayMode::LOOP_ONE: return "loop_one";
    }
    return "sequential";
}

const char *sd_status_api_name(SdStatus status) {
    switch (status) {
        case SdStatus::MOUNTED: return "mounted";
        case SdStatus::MOUNT_FAILED: return "mount_failed";
        case SdStatus::UNINITIALIZED: return "uninitialized";
    }
    return "uninitialized";
}

void rgb_hex(uint32_t color, char output[7]) {
    std::snprintf(output, 7, "%06lX",
                  static_cast<unsigned long>(color & 0xFFFFFFU));
}

bool parse_rgb_hex(const char *color, uint32_t &value) {
    if (color == nullptr || std::strlen(color) != 6) return false;
    value = 0;
    for (std::size_t index = 0; index < 6; ++index) {
        const unsigned char character =
            static_cast<unsigned char>(color[index]);
        if (!std::isxdigit(character)) return false;
        value <<= 4;
        if (character >= '0' && character <= '9') {
            value |= static_cast<uint32_t>(character - '0');
        } else {
            value |= static_cast<uint32_t>(
                std::tolower(character) - 'a' + 10);
        }
    }
    return true;
}

bool write_sd_chunk(int output_fd, const uint8_t *data, std::size_t length,
                    uint64_t offset, const char *log_prefix) {
    std::size_t output_written = 0;
    uint8_t failed_attempts = 0;
    const uint32_t started_ms = millis();
    while (output_written < length) {
        const std::size_t chunk_written = sd_file_write(output_fd,
            data + output_written, length - output_written);
        if (chunk_written == 0) {
            ++failed_attempts;
            if (failed_attempts >= LOCAL_UPLOAD_SD_WRITE_RETRY_COUNT) break;
            delay(LOCAL_UPLOAD_SD_WRITE_RETRY_DELAY_MS * failed_attempts);
            continue;
        }
        output_written += chunk_written;
        failed_attempts = 0;
    }
    if (output_written == length) return true;
    Serial.println("[");
    return false;
}

void rollback_committed_upload() {
    if (!s_upload.committed) return;
    if (!remove_sd_file(s_upload.final_path, "rejected upload")) {
        Serial.println("[local-upload] could not roll back file");
    }
    s_upload.committed = false;
}

bool begin_upload(const HTTPUpload &upload) {
    if (s_upload.aborted) reset_upload_state();
    if (s_video_session.active) {
        upload_fail("Another video upload session is active");
        return false;
    }
    if (s_upload.file_seen) {
        rollback_committed_upload();
        upload_fail("Exactly one video file is required");
        return false;
    }
    s_upload.file_seen = true;

    if (upload.name != "video") {
        upload_fail("Multipart file field must be named 'video'");
        return false;
    }
    const String filename = s_server->arg("filename");
    const String expected_hash = s_server->arg("sha256");
    if (!valid_video_filename(filename.c_str())) {
        upload_fail("Video filename is invalid");
        return false;
    }
    if (!valid_sha256_hex(expected_hash.c_str())) {
        upload_fail("Video SHA-256 is invalid");
        return false;
    }
    if (s_server->clientContentLength() <= 0) {
        upload_fail("A valid Content-Length is required");
        return false;
    }

    std::snprintf(s_upload.final_path, sizeof(s_upload.final_path), "%s/%s",
                  VIDEO_DIRECTORY, filename.c_str());
    copy_text(s_upload.filename, sizeof(s_upload.filename), filename.c_str());
    std::snprintf(s_upload.partial_path, sizeof(s_upload.partial_path),
                  "%s.part", s_upload.final_path);

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        upload_fail("SD lock timeout checking video directory");
        return false;
    }
    File directory = SD.open(VIDEO_DIRECTORY);
    const bool directory_available = directory && directory.isDirectory();
    directory.close();
    const bool final_exists = SD.exists(s_upload.final_path);
    sd_mutex_unlock();
    if (!directory_available) {
        upload_fail("Media directory is unavailable");
        return false;
    }
    if (final_exists) {
        upload_fail("A file with that filename already exists");
        return false;
    }
    if (!remove_sd_file(s_upload.partial_path, "stale partial upload")) {
        upload_fail("Could not remove stale partial file");
        return false;
    }

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        upload_fail("SD lock timeout checking free space");
        return false;
    }
    const uint64_t total_bytes = SD.totalBytes();
    const uint64_t used_bytes = SD.usedBytes();
    sd_mutex_unlock();
    if (total_bytes == 0 || used_bytes > total_bytes) {
        upload_fail("Could not determine free SD space");
        return false;
    }
    const uint64_t free_bytes = total_bytes - used_bytes;
    if (static_cast<uint64_t>(s_server->clientContentLength()) > free_bytes) {
        upload_fail("Insufficient free SD space");
        return false;
    }

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        upload_fail("SD lock timeout creating partial video file");
        return false;
    }
    s_upload.sd_locked = true;
    s_upload.max_video_bytes = free_bytes;
    if (!arm_upload_watchdog(LOCAL_UPLOAD_IDLE_TIMEOUT_MS)) {
        upload_fail("Could not start upload idle watchdog");
        return false;
    }
    s_upload.output_fd = sd_file_open_for_write(s_upload.partial_path);
    if (s_upload.output_fd < 0) {
        upload_fail("Could not create partial video file");
        return false;
    }

    mbedtls_sha256_init(&s_upload.sha);
    s_upload.sha_initialized = true;
    if (mbedtls_sha256_starts_ret(&s_upload.sha, 0) != 0) {
        upload_fail("Could not start SHA-256 verification");
        return false;
    }
    s_upload.active = true;
    s_upload.ui_generation = next_upload_ui_generation();
    s_upload.ui_announced = true;
    s_upload.ui_published_ms = millis();
    publish_upload_ui(filename.c_str(), 0, 0, s_upload.ui_generation,
                      true, false, true);
    Serial.println("[local-upload] receiving");
    return true;
}

bool write_upload_chunk(const uint8_t *data, std::size_t length) {
    if (!s_upload.active || s_upload.failed || length == 0) {
        return !s_upload.failed;
    }
    // This callback is the actual multipart body-receive path. Record receipt
    // immediately, then pause the client-idle clock while the device processes
    // the chunk. SD stalls have their own, shorter watchdog below.
    if (!reset_video_upload_idle_watchdog()) {
        upload_fail("Could not reset upload idle watchdog");
        return false;
    }
    if (static_cast<uint64_t>(s_upload.written) >
            s_upload.max_video_bytes ||
        static_cast<uint64_t>(length) >
            s_upload.max_video_bytes -
                static_cast<uint64_t>(s_upload.written)) {
        upload_fail("Video exceeds available SD space");
        return false;
    }
    if (!pause_video_upload_idle_watchdog()) {
        upload_fail("Could not pause upload idle watchdog");
        return false;
    }
    const bool write_complete = write_sd_chunk(
        s_upload.output_fd, data, length, s_upload.written, "local-upload");
    const int sha_result =
        write_complete
            ? mbedtls_sha256_update_ret(&s_upload.sha, data, length)
            : 0;
    if (!write_complete || sha_result != 0) {
        if (!write_complete) {
            upload_fail("SD write stalled during upload");
        } else {
            upload_fail("Could not update SHA-256 verification");
        }
        return false;
    }
    s_upload.written += length;
    if (millis() - s_upload.ui_published_ms >= 100U) {
        publish_upload_ui(s_upload.filename,
                          s_upload.written, 0, s_upload.ui_generation,
                          true, false, false);
        s_upload.ui_published_ms = millis();
    }
    // Start a fresh client-silence window only after all device-side work for
    // this chunk has completed. A slow successful SD write therefore cannot
    // consume any of the 35-second network-idle allowance.
    if (!resume_video_upload_idle_watchdog()) {
        upload_fail("Could not reset upload idle watchdog");
        return false;
    }
    return true;
}

void finish_upload(const HTTPUpload &upload) {
    if (s_upload.failed || !s_upload.active) return;
    // The complete body has arrived; response finalization is not upload idle
    // time and must not let the watchdog close the client connection.
    disarm_upload_watchdog();
    const bool durable = sd_file_sync_and_close(s_upload.output_fd);
    sd_mutex_unlock();
    s_upload.sd_locked = false;
    s_upload.active = false;

    if (!durable) {
        upload_fail("Could not durably persist video upload");
        return;
    }

    uint8_t digest[32];
    char digest_hex[65] = {};
    if (s_upload.written == 0 || s_upload.written != upload.totalSize ||
        mbedtls_sha256_finish_ret(&s_upload.sha, digest) != 0) {
        mbedtls_sha256_free(&s_upload.sha);
        s_upload.sha_initialized = false;
        upload_fail("Video upload was incomplete");
        return;
    }
    mbedtls_sha256_free(&s_upload.sha);
    s_upload.sha_initialized = false;
    bytes_to_hex(digest, sizeof(digest), digest_hex, sizeof(digest_hex));
    if (!sha256_hex_equal(digest_hex, s_server->arg("sha256").c_str())) {
        upload_fail("Video SHA-256 does not match");
        return;
    }

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        upload_fail("SD lock timeout finalizing video file");
        return;
    }
    const bool renamed = SD.rename(s_upload.partial_path, s_upload.final_path);
    sd_mutex_unlock();
    if (!renamed) {
        upload_fail("Could not finalize video file");
        return;
    }
    s_upload.committed = true;
    Serial.println("[local-upload] verified");
}

void handle_upload_data() {
    String content_type = s_server->header("Content-Type");
    content_type.toLowerCase();
    if (!content_type.startsWith("multipart/")) {
        upload_fail("Multipart form data is required");
        send_error(400, s_upload.error);
        s_server->client().stop();
        return;
    }
    HTTPUpload &upload = s_server->upload();
    if (upload.status == UPLOAD_FILE_START &&
        !valid_mutating_request_host()) {
        upload_fail("Host header is not allowed");
        send_error(403, s_upload.error);
        s_server->client().stop();
        return;
    }
    switch (upload.status) {
        case UPLOAD_FILE_START:
            if (!begin_upload(upload)) {
                send_error(400, s_upload.error);
                s_server->client().stop();
            }
            break;
        case UPLOAD_FILE_WRITE:
            if (!write_upload_chunk(upload.buf, upload.currentSize)) {
                send_error(400, s_upload.error);
                s_server->client().stop();
            }
            break;
        case UPLOAD_FILE_END:
            finish_upload(upload);
            break;
        case UPLOAD_FILE_ABORTED:
            s_upload.aborted = true;
            upload_fail(s_upload_watchdog_expired.load(
                            std::memory_order_acquire)
                            ? "Video upload timed out waiting for data"
                            : "Video upload was aborted");
            break;
    }
}

void handle_upload_response() {
    if (!valid_mutating_request_host()) {
        send_error(403, "Host header is not allowed");
    } else if (!s_upload.file_seen) {
        send_error(400, "Multipart request must include a video file");
    } else if (s_upload.failed || !s_upload.committed) {
        send_error(400, s_upload.error[0] == '\0'
                            ? "Video upload failed"
                            : s_upload.error);
    } else {
        // Publish completion before queueing the existing catalog refresh.
        // The loop task will keep the screen up until that exact refresh has
        // been drained, even if it observes this snapshot immediately.
        publish_upload_ui(s_upload.filename,
                          s_upload.written, s_upload.written,
                          s_upload.ui_generation, false, true, false);
        if (!enqueue_catalog_refresh()) {
            reset_upload_state();
            return;
        }
        publish_upload_ui(s_upload.filename,
                          s_upload.written, s_upload.written,
                          s_upload.ui_generation, false, true, true);
        s_upload.ui_announced = false;
        JsonDocument document;
        document["success"] = true;
        document["filename"] = s_server->arg("filename");
        document["size"] = s_upload.written;
        String body;
        serializeJson(document, body);
        send_json(201, body);
    }
    reset_upload_state();
}

bool parse_video_upload_json(JsonDocument &document) {
    if (!valid_mutating_request_host()) {
        send_error(403, "Host header is not allowed");
        return false;
    }
    if (!s_server->header("Content-Type").equalsIgnoreCase(
            "application/json")) {
        send_error(400, "Content-Type must be application/json");
        return false;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A small JSON request body is required");
        return false;
    }
    const DeserializationError error =
        deserializeJson(document, s_server->arg("plain"));
    if (error || !document.is<JsonObject>()) {
        send_error(400, "Request body must be a JSON object");
        return false;
    }
    return true;
}

void send_video_session_json(int status) {
    JsonDocument document;
    document["success"] = true;
    document["sessionId"] = s_video_session.id;
    document["filename"] = s_video_session.filename;
    document["offset"] = s_video_session.committed_offset;
    document["size"] = s_video_session.expected_bytes;
    document["chunkSize"] = LOCAL_VIDEO_UPLOAD_CHUNK_BYTES;
    String body;
    serializeJson(document, body);
    send_json(status, body);
}

bool inspect_video_partial_size_locked(uint64_t &size) {
    File partial = SD.open(s_video_session.partial_path, FILE_READ);
    if (!partial || partial.isDirectory()) {
        partial.close();
        return false;
    }
    size = static_cast<uint64_t>(partial.size());
    partial.close();
    return true;
}

// ---------------------------------------------------------------------------
// Video upload session I/O.
//
// One .part descriptor stays open for the whole session. Chunk bodies are
// staged in a PSRAM block and written in LOCAL_VIDEO_UPLOAD_WRITE_BLOCK_BYTES
// pieces; the tail is written when the chunk ends so the committed offset is
// exact. The descriptor is fsynced every LOCAL_VIDEO_UPLOAD_SYNC_INTERVAL_BYTES
// of committed data and at finalize. s_video_io.sha always covers exactly
// [0, committed_offset); each chunk hashes into chunk_sha, which replaces it
// only when the chunk is committed.
// ---------------------------------------------------------------------------

void close_video_session_file() {
    if (s_video_io.fd >= 0) sd_file_close(s_video_io.fd);
}

// Playback holds the SD mutex for a whole file, so it is held off for exactly
// as long as a chunked video upload session is open.
void sync_upload_playback_hold() {
    if (s_video_session.active) {
        app_upload_hold_playback();
    } else {
        app_upload_release_playback();
    }
}

// SD lock wait for upload requests: if playback was running it has just been
// asked to stop, so allow it time to reach a frame boundary and let go.
uint32_t upload_sd_lock_timeout_ms(bool playback_was_running) {
    return playback_was_running ? LOCAL_VIDEO_UPLOAD_PLAYBACK_STOP_WAIT_MS
                                : LOCAL_SERVER_SD_LOCK_TIMEOUT_MS;
}

// For callers that do not hold the SD mutex (cancel, expiry, server stop).
// The descriptor is closed even if the lock times out: leaking it would keep
// the .part file open and block its removal.
void close_video_session_file_guarded() {
    if (s_video_io.fd < 0) return;
    const bool locked = sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS);
    close_video_session_file();
    if (locked) sd_mutex_unlock();
}

void hold_wifi_awake_for_video_upload() {
    if (s_video_io.wifi_sleep_overridden) return;
    s_video_io.saved_wifi_sleep = WiFi.getSleep();
    s_video_io.wifi_sleep_overridden = true;
    if (s_video_io.saved_wifi_sleep == WIFI_PS_NONE) return;
    if (WiFi.setSleep(WIFI_PS_NONE)) {
        Serial.printf("[video-upload] Wi-Fi modem sleep off (was %d)\n",
                      static_cast<int>(s_video_io.saved_wifi_sleep));
    } else {
        Serial.println("[video-upload] could not turn Wi-Fi modem sleep off");
    }
}

void restore_wifi_sleep_after_video_upload() {
    if (!s_video_io.wifi_sleep_overridden) return;
    s_video_io.wifi_sleep_overridden = false;
    if (s_video_io.saved_wifi_sleep == WIFI_PS_NONE) return;
    if (WiFi.setSleep(s_video_io.saved_wifi_sleep)) {
        Serial.printf("[video-upload] Wi-Fi modem sleep restored to %d\n",
                      static_cast<int>(s_video_io.saved_wifi_sleep));
    } else {
        Serial.println("[video-upload] could not restore Wi-Fi modem sleep");
    }
}

void free_video_chunk_hash() {
    if (!s_video_io.chunk_sha_initialized) return;
    mbedtls_sha256_free(&s_video_io.chunk_sha);
    s_video_io.chunk_sha_initialized = false;
}

// Releases everything a session owns: descriptor, staging block, hashes and
// the Wi-Fi sleep override. Safe to call when nothing is held.
void end_video_session_io() {
    close_video_session_file();
    free_video_chunk_hash();
    if (s_video_io.sha_initialized) {
        mbedtls_sha256_free(&s_video_io.sha);
        s_video_io.sha_initialized = false;
    }
    s_video_io.sha_valid = false;
    s_video_io.buffer.attach(nullptr, 0);
    if (s_video_io.block != nullptr) {
        heap_caps_free(s_video_io.block);
        s_video_io.block = nullptr;
    }
    s_video_io.synced_offset = 0;
    restore_wifi_sleep_after_video_upload();
}

// Prepares I/O for a brand-new session (offset 0, empty .part file).
bool begin_video_session_io() {
    end_video_session_io();
    s_video_io.block = static_cast<uint8_t *>(heap_caps_malloc(
        LOCAL_VIDEO_UPLOAD_WRITE_BLOCK_BYTES,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s_video_io.block == nullptr) {
        s_video_io.block = static_cast<uint8_t *>(heap_caps_malloc(
            LOCAL_VIDEO_UPLOAD_WRITE_BLOCK_BYTES, MALLOC_CAP_8BIT));
    }
    if (s_video_io.block == nullptr) return false;
    s_video_io.buffer.attach(s_video_io.block,
                             LOCAL_VIDEO_UPLOAD_WRITE_BLOCK_BYTES);
    mbedtls_sha256_init(&s_video_io.sha);
    s_video_io.sha_initialized = true;
    s_video_io.sha_valid = mbedtls_sha256_starts_ret(&s_video_io.sha, 0) == 0;
    s_video_io.synced_offset = 0;
    s_video_io.started_ms = millis();
    hold_wifi_awake_for_video_upload();
    return true;
}

// Brings the .part file back to the committed offset after the descriptor was
// closed or failed. The card is the truth: a larger file is truncated; a
// smaller file (unsynced bytes lost with a failed handle) moves the committed
// offset back and invalidates the running hash, so finalize re-hashes the file.
bool restore_video_partial_to_committed_locked(uint64_t &actual_offset) {
    close_video_session_file();
    uint64_t size = 0;
    if (!inspect_video_partial_size_locked(size)) return false;
    if (size > s_video_session.committed_offset) {
        if (!sd_file_truncate(s_video_session.partial_path,
                              s_video_session.committed_offset)) {
            return false;
        }
    } else if (size < s_video_session.committed_offset) {
        Serial.printf(
            "[video-upload] partial file holds %llu of %llu committed bytes; "
            "resuming from %llu (finalize will re-hash the file)\n",
            static_cast<unsigned long long>(size),
            static_cast<unsigned long long>(
                s_video_session.committed_offset),
            static_cast<unsigned long long>(size));
        s_video_session.committed_offset = size;
        s_video_io.sha_valid = false;
    }
    if (!inspect_video_partial_size_locked(actual_offset)) return false;
    if (actual_offset != s_video_session.committed_offset) return false;
    // Truncation fsyncs; an untouched size came from a synced directory entry.
    s_video_io.synced_offset = actual_offset;
    return true;
}

bool restore_video_partial_to_committed(uint64_t &actual_offset) {
    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) return false;
    bool healthy = restore_video_partial_to_committed_locked(actual_offset);
    if (!healthy) {
        Serial.println(
            "[video-upload] partial-file health check failed; remounting SD");
        if (sd_card_retry()) {
            healthy = restore_video_partial_to_committed_locked(actual_offset);
        }
    }
    sd_mutex_unlock();
    return healthy;
}

// Called with the SD mutex held at the start of every chunk. A healthy open
// descriptor costs one fstat (no card I/O); otherwise the file is restored to
// the committed offset (remounting once if needed) and reopened for append.
bool ensure_video_session_file_open_locked() {
    if (s_video_io.fd >= 0) {
        uint64_t size = 0;
        if (sd_file_size(s_video_io.fd, size) &&
            size == s_video_session.committed_offset) {
            return true;
        }
        Serial.printf(
            "[video-upload] open partial size %llu != committed %llu; "
            "reopening\n",
            static_cast<unsigned long long>(size),
            static_cast<unsigned long long>(
                s_video_session.committed_offset));
    }
    uint64_t actual_offset = 0;
    bool healthy = restore_video_partial_to_committed_locked(actual_offset);
    if (!healthy) {
        Serial.println(
            "[video-upload] partial-file health check failed; remounting SD");
        healthy = sd_card_retry() &&
            restore_video_partial_to_committed_locked(actual_offset);
    }
    if (!healthy) return false;
    s_video_io.fd = sd_file_open_for_write(s_video_session.partial_path, true);
    return s_video_io.fd >= 0;
}

void release_video_chunk_resources() {
    if (s_video_chunk.sd_locked) {
        sd_mutex_unlock();
        s_video_chunk.sd_locked = false;
    }
    free_video_chunk_hash();
    s_video_chunk.active = false;
}

void video_chunk_fail(const char *message, int status = 400,
                      bool restore_partial = false) {
    if (!s_video_chunk.failed) {
        copy_text(s_video_chunk.error, sizeof(s_video_chunk.error), message);
        Serial.println("[video-upload] operation failed");
        s_video_chunk.response_status = status;
    }
    s_video_chunk.failed = true;
    release_video_chunk_resources();
    s_video_chunk.durable_offset = s_video_session.committed_offset;
    // Never keep writing through a descriptor that failed: FatFs marks the
    // file object as failed. Closing, truncating to the committed offset and
    // reopening on the next chunk gives the retry a clean handle.
    if (restore_partial &&
        !restore_video_partial_to_committed(s_video_chunk.durable_offset)) {
        copy_text(s_video_chunk.error, sizeof(s_video_chunk.error),
                  "Could not restore the durable video upload offset");
        s_video_chunk.response_status = 503;
    }
    s_video_chunk.durable_offset = s_video_session.committed_offset;
}

void reset_video_chunk_state() {
    release_video_chunk_resources();
    s_video_chunk = VideoChunkState{};
}

bool cancel_video_upload_session(const char *expected_session_id,
                                 const char *partial_kind,
                                 bool remember_cancellation) {
    if (!s_video_session.active || expected_session_id == nullptr ||
        std::strcmp(s_video_session.id, expected_session_id) != 0) {
        return false;
    }

    char expected_partial_path[sizeof(s_video_session.partial_path)] = {};
    copy_text(expected_partial_path, sizeof(expected_partial_path),
              s_video_session.partial_path);
    reset_video_chunk_state();
    close_video_session_file_guarded();

    // Revalidate both identity and path immediately before deletion. This
    // keeps cleanup scoped to the session that was selected for cancellation.
    if (!s_video_session.active ||
        std::strcmp(s_video_session.id, expected_session_id) != 0 ||
        std::strcmp(s_video_session.partial_path, expected_partial_path) != 0 ||
        !remove_sd_file(expected_partial_path, partial_kind)) {
        return false;
    }

    end_video_session_io();
    if (remember_cancellation) {
        publish_video_session_ui(false, false, true);
        s_video_session.active = false;
        s_video_session.cancelled = true;
    } else {
        publish_video_session_ui(false, false, true);
        s_video_session = VideoUploadSession{};
    }
    sync_upload_playback_hold();
    return true;
}

void expire_idle_video_upload_session() {
    if (!s_video_session.active ||
        millis() - s_video_session.last_activity_ms <
            kVideoUploadSessionIdleTimeoutMs) {
        return;
    }

    char expired_session_id[sizeof(s_video_session.id)] = {};
    copy_text(expired_session_id, sizeof(expired_session_id),
              s_video_session.id);
    if (cancel_video_upload_session(expired_session_id,
                                    "expired video upload", false)) {
        Serial.println("[video-upload] idle session expired");
    }
}

void send_video_chunk_error() {
    JsonDocument document;
    document["success"] = false;
    document["error"] = s_video_chunk.error[0] == '\0'
        ? "Video chunk upload failed"
        : s_video_chunk.error;
    document["offset"] = s_video_chunk.durable_offset;
    String body;
    serializeJson(document, body);
    send_json(s_video_chunk.response_status, body);
}

bool video_session_matches(const char *filename, uint64_t size,
                           const char *sha256) {
    return s_video_session.active &&
        std::strcmp(s_video_session.filename, filename) == 0 &&
        s_video_session.expected_bytes == size &&
        sha256_hex_equal(s_video_session.expected_sha256, sha256);
}

void handle_video_upload_start() {
    JsonDocument request;
    if (!parse_video_upload_json(request)) return;
    if (s_upload.active || s_upload.file_seen) {
        send_error(409, "Another video upload is active");
        return;
    }
    if (!request["filename"].is<const char *>() ||
        !request["size"].is<uint64_t>() ||
        !request["sha256"].is<const char *>()) {
        send_error(400, "JSON body must contain filename, size, and sha256");
        return;
    }
    const char *filename = request["filename"];
    const uint64_t expected_bytes = request["size"].as<uint64_t>();
    const char *expected_sha256 = request["sha256"];
    if (!valid_video_filename(filename)) {
        send_error(400, "Video filename is invalid");
        return;
    }
    if (expected_bytes == 0) {
        send_error(400, "Video size must be greater than zero");
        return;
    }
    if (!valid_sha256_hex(expected_sha256)) {
        send_error(400, "Video SHA-256 is invalid");
        return;
    }
    // Hold playback off before touching the SD card; the guard releases the
    // hold again on every return unless a session is open by then.
    const bool playback_was_running = app_upload_hold_playback();
    struct PlaybackHoldSync {
        ~PlaybackHoldSync() { sync_upload_playback_hold(); }
    } playback_hold_sync;
    if (video_session_matches(filename, expected_bytes, expected_sha256)) {
        uint64_t actual_offset = 0;
        if (!restore_video_partial_to_committed(actual_offset)) {
            send_error(503, "Could not verify the durable video upload offset");
            return;
        }
        s_video_session.last_activity_ms = millis();
        publish_video_session_ui(true, false, false);
        send_video_session_json(200);
        return;
    }
    if (s_video_session.active) {
        send_error(409, "Another video upload session is active");
        return;
    }

    VideoUploadSession session;
    session.active = true;
    session.expected_bytes = expected_bytes;
    copy_text(session.filename, sizeof(session.filename), filename);
    copy_text(session.expected_sha256, sizeof(session.expected_sha256),
              expected_sha256);
    std::snprintf(session.final_path, sizeof(session.final_path), "%s/%s",
                  VIDEO_DIRECTORY, filename);
    std::snprintf(session.partial_path, sizeof(session.partial_path),
                  "%s.part", session.final_path);
    std::snprintf(session.id, sizeof(session.id), "%08lx%08lx",
                  static_cast<unsigned long>(esp_random()),
                  static_cast<unsigned long>(esp_random()));

    if (!sd_mutex_lock(upload_sd_lock_timeout_ms(playback_was_running))) {
        send_error(503, "SD card is busy");
        return;
    }
    File directory = SD.open(VIDEO_DIRECTORY);
    const bool directory_available = directory && directory.isDirectory();
    directory.close();
    const bool final_exists = SD.exists(session.final_path);
    const uint64_t total_bytes = SD.totalBytes();
    const uint64_t used_bytes = SD.usedBytes();
    bool partial_removed = true;
    if (SD.exists(session.partial_path)) {
        partial_removed = SD.remove(session.partial_path) &&
            !SD.exists(session.partial_path);
    }
    if (!directory_available || final_exists || total_bytes == 0 ||
        used_bytes > total_bytes || !partial_removed ||
        expected_bytes > total_bytes - used_bytes) {
        sd_mutex_unlock();
        if (!directory_available) {
            send_error(500, "Media directory is unavailable");
        } else if (final_exists) {
            send_error(409, "A file with that filename already exists");
        } else if (!partial_removed) {
            send_error(500, "Could not remove stale partial file");
        } else if (total_bytes == 0 || used_bytes > total_bytes) {
            send_error(500, "Could not determine free SD space");
        } else {
            send_error(400, "Insufficient free SD space");
        }
        return;
    }
    int output_fd = sd_file_open_for_write(session.partial_path);
    const bool created = output_fd >= 0 && sd_file_sync_and_close(output_fd);
    sd_mutex_unlock();
    if (!created) {
        send_error(500, "Could not create partial video file");
        return;
    }

    if (!begin_video_session_io()) {
        remove_sd_file(session.partial_path, "unused video upload");
        send_error(503, "Not enough memory for a video upload");
        return;
    }

    session.last_activity_ms = millis();
    s_video_session = session;
    s_upload_ui_generation = next_upload_ui_generation();
    publish_video_session_ui(true, false, true);
    Serial.println("[video-upload] started");
    send_video_session_json(201);
}

bool begin_video_chunk() {
    reset_video_chunk_state();
    s_video_chunk.started_us = esp_timer_get_time();
    s_video_chunk.durable_offset = s_video_session.committed_offset;
    if (!valid_mutating_request_host()) {
        video_chunk_fail("Host header is not allowed", 403);
        return false;
    }
    if (!s_video_session.active) {
        video_chunk_fail("Video upload session was not found", 404);
        return false;
    }
    const String session_id = s_server->header("X-Upload-Session");
    if (session_id != s_video_session.id) {
        video_chunk_fail("Video upload session was not found", 404);
        return false;
    }
    uint64_t requested_offset = 0;
    if (!parse_decimal_uint64(s_server->header("X-Upload-Offset"),
                              requested_offset)) {
        video_chunk_fail("Video chunk offset is invalid");
        return false;
    }
    s_video_chunk.requested_offset = requested_offset;
    if (requested_offset != s_video_session.committed_offset) {
        video_chunk_fail("Video chunk offset does not match committed offset",
                         409);
        return false;
    }
    const int content_length = s_server->clientContentLength();
    if (content_length <= 0 ||
        content_length > static_cast<int>(LOCAL_VIDEO_UPLOAD_CHUNK_BYTES)) {
        video_chunk_fail("Video chunk must be between 1 byte and 256 KiB");
        return false;
    }
    const uint64_t chunk_bytes = static_cast<uint64_t>(content_length);
    if (requested_offset > s_video_session.expected_bytes ||
        chunk_bytes > s_video_session.expected_bytes - requested_offset) {
        video_chunk_fail("Video chunk exceeds the declared video size");
        return false;
    }
    if (!s_video_io.buffer.attached() || !s_video_io.sha_initialized) {
        video_chunk_fail("Video upload buffer is unavailable", 503);
        return false;
    }

    const bool playback_was_running = app_upload_hold_playback();
    if (!sd_mutex_lock(upload_sd_lock_timeout_ms(playback_was_running))) {
        video_chunk_fail("SD card is busy", 503);
        return false;
    }
    s_video_chunk.sd_locked = true;
    if (!ensure_video_session_file_open_locked()) {
        video_chunk_fail("Could not open partial video file", 503, true);
        return false;
    }
    // Restoring the file can move the committed offset back (lost unsynced
    // bytes); the client then resumes from the offset in the 409 reply.
    s_video_chunk.durable_offset = s_video_session.committed_offset;
    if (requested_offset != s_video_session.committed_offset) {
        video_chunk_fail("Video chunk offset does not match committed offset",
                         409);
        return false;
    }
    mbedtls_sha256_init(&s_video_io.chunk_sha);
    s_video_io.chunk_sha_initialized = true;
    mbedtls_sha256_clone(&s_video_io.chunk_sha, &s_video_io.sha);
    s_video_io.buffer.begin(requested_offset);
    s_video_chunk.expected_bytes = chunk_bytes;
    s_video_chunk.active = true;
    s_video_session.last_activity_ms = millis();
    return true;
}

// UploadBlockBuffer sink: hashes and writes one staged block to the open .part
// descriptor. A short write is followed by one immediate second call, which
// on a failed FatFs file returns -1 and logs the errno; there is no delayed
// retry on the same handle because FatFs keeps the file object failed.
std::size_t write_video_block(void *, const uint8_t *data,
                              std::size_t length) {
    const int64_t hash_started_us = esp_timer_get_time();
    if (mbedtls_sha256_update_ret(&s_video_io.chunk_sha, data, length) != 0) {
        Serial.println("[video-upload] SHA-256 update failed");
        return 0;
    }
    const int64_t write_started_us = esp_timer_get_time();
    s_video_chunk.hash_us += write_started_us - hash_started_us;
    std::size_t written = sd_file_write(s_video_io.fd, data, length);
    if (written > 0 && written < length) {
        written += sd_file_write(s_video_io.fd, data + written,
                                 length - written);
    }
    const int64_t elapsed_us = esp_timer_get_time() - write_started_us;
    s_video_chunk.sd_us += elapsed_us;
    if (elapsed_us > s_video_chunk.max_write_us) {
        s_video_chunk.max_write_us = elapsed_us;
    }
    if (elapsed_us > static_cast<int64_t>(
                         LOCAL_VIDEO_UPLOAD_SLOW_WRITE_MS) * 1000) {
        ++s_video_chunk.slow_writes;
    }
    if (written != length) {
        Serial.printf(
            "[video-upload] SD write failed at byte %llu (%u/%u block bytes "
            "written, %lums)\n",
            static_cast<unsigned long long>(
                s_video_io.buffer.base_offset() + written),
            static_cast<unsigned>(written), static_cast<unsigned>(length),
            static_cast<unsigned long>(elapsed_us / 1000));
    }
    return written;
}

// Reads the chunk body straight from the socket into the staging block in
// bulk. WebServer's own raw loop reads byte by byte through Stream::readBytes
// and busy-waits on an empty socket; this loop sleeps one tick instead so the
// UI task on the same core keeps running.
bool receive_video_chunk_body() {
    WiFiClient client = s_server->client();
    UploadBlockBuffer &buffer = s_video_io.buffer;
    uint32_t last_progress_ms = millis();
    while (s_video_chunk.written < s_video_chunk.expected_bytes) {
        std::size_t wanted = buffer.space();
        const uint64_t remaining =
            s_video_chunk.expected_bytes - s_video_chunk.written;
        if (wanted > remaining) wanted = static_cast<std::size_t>(remaining);
        const int64_t wait_started_us = esp_timer_get_time();
        int received = 0;
        if (client.available() > 0) {
            received = client.read(buffer.tail(), wanted);
        }
        if (received > 0) {
            buffer.advance(static_cast<std::size_t>(received));
            s_video_chunk.written += static_cast<uint64_t>(received);
            s_video_chunk.body_consumed += static_cast<uint64_t>(received);
            s_video_chunk.recv_us += esp_timer_get_time() - wait_started_us;
            last_progress_ms = millis();
            if (buffer.full() && !buffer.flush(write_video_block, nullptr)) {
                video_chunk_fail("SD write failed during video chunk upload",
                                 503, true);
                return false;
            }
            continue;
        }
        if (received < 0 || !client.connected()) {
            video_chunk_fail("Video chunk upload was aborted", 400, true);
            return false;
        }
        if (millis() - last_progress_ms >=
            LOCAL_VIDEO_UPLOAD_BODY_IDLE_TIMEOUT_MS) {
            video_chunk_fail("Video chunk upload timed out waiting for data",
                             408, true);
            return false;
        }
        delay(1);
        s_video_chunk.recv_us += esp_timer_get_time() - wait_started_us;
    }
    return true;
}

// After a failed chunk, consume the rest of the body in bulk so the client is
// able to read the JSON error (and its durable offset) instead of seeing a
// reset. Gives up when the client goes silent or disconnects.
void drain_video_chunk_body(int content_length) {
    if (content_length <= 0 ||
        content_length > static_cast<int>(LOCAL_VIDEO_UPLOAD_CHUNK_BYTES)) {
        return;
    }
    static uint8_t fallback[512];
    uint8_t *scratch = s_video_io.block != nullptr ? s_video_io.block
                                                   : fallback;
    const std::size_t scratch_size = s_video_io.block != nullptr
        ? LOCAL_VIDEO_UPLOAD_WRITE_BLOCK_BYTES
        : sizeof(fallback);
    WiFiClient client = s_server->client();
    const uint64_t total = static_cast<uint64_t>(content_length);
    uint32_t last_progress_ms = millis();
    while (s_video_chunk.body_consumed < total) {
        std::size_t wanted = scratch_size;
        if (wanted > total - s_video_chunk.body_consumed) {
            wanted = static_cast<std::size_t>(total -
                                              s_video_chunk.body_consumed);
        }
        int received = 0;
        if (client.available() > 0) received = client.read(scratch, wanted);
        if (received > 0) {
            s_video_chunk.body_consumed += static_cast<uint64_t>(received);
            last_progress_ms = millis();
            continue;
        }
        if (received < 0 || !client.connected() ||
            millis() - last_progress_ms >=
                LOCAL_VIDEO_UPLOAD_BODY_IDLE_TIMEOUT_MS) {
            return;
        }
        delay(1);
    }
}

bool write_video_chunk(const uint8_t *data, std::size_t length) {
    if (!s_video_chunk.active || s_video_chunk.failed || length == 0) {
        return !s_video_chunk.failed;
    }
    if (s_video_chunk.written > s_video_chunk.expected_bytes ||
        static_cast<uint64_t>(length) >
            s_video_chunk.expected_bytes - s_video_chunk.written) {
        video_chunk_fail("Video chunk exceeded its Content-Length", 400,
                         true);
        return false;
    }
    if (!s_video_io.buffer.append(data, length, write_video_block, nullptr)) {
        video_chunk_fail("SD write failed during video chunk upload", 503,
                         true);
        return false;
    }
    s_video_chunk.written += length;
    s_video_chunk.body_consumed += length;
    return true;
}

void log_accepted_video_chunk(uint64_t sync_us) {
    const int64_t total_us = esp_timer_get_time() - s_video_chunk.started_us;
    Serial.println("[video-upload] chunk accepted");
}

void finish_video_chunk(const HTTPRaw &raw) {
    if (s_video_chunk.failed || !s_video_chunk.active) return;
    if (s_video_chunk.written != s_video_chunk.expected_bytes ||
        s_video_chunk.written != raw.totalSize) {
        video_chunk_fail("Video chunk upload was incomplete", 400, true);
        return;
    }
    if (!s_video_io.buffer.flush(write_video_block, nullptr)) {
        video_chunk_fail("SD write failed during video chunk upload", 503,
                         true);
        return;
    }
    const uint64_t expected_offset =
        s_video_chunk.requested_offset + s_video_chunk.written;
    uint64_t file_size = 0;
    if (s_video_io.buffer.written() != s_video_chunk.written ||
        !sd_file_size(s_video_io.fd, file_size) ||
        file_size != expected_offset) {
        video_chunk_fail("Durable video chunk size did not match request", 503,
                         true);
        return;
    }
    int64_t sync_us = 0;
    if (upload_sync_due(expected_offset, s_video_io.synced_offset,
                        LOCAL_VIDEO_UPLOAD_SYNC_INTERVAL_BYTES)) {
        const int64_t sync_started_us = esp_timer_get_time();
        const bool synced = sd_file_sync(s_video_io.fd);
        sync_us = esp_timer_get_time() - sync_started_us;
        if (!synced) {
            video_chunk_fail("Could not durably persist video chunk", 503,
                             true);
            return;
        }
        s_video_io.synced_offset = expected_offset;
    }
    // Commit: the running hash now covers exactly [0, expected_offset).
    mbedtls_sha256_clone(&s_video_io.sha, &s_video_io.chunk_sha);
    s_video_session.committed_offset = expected_offset;
    s_video_session.last_activity_ms = millis();
    s_video_chunk.durable_offset = expected_offset;
    s_video_chunk.complete = true;
    release_video_chunk_resources();
    publish_video_session_ui(true, false, false);
    log_accepted_video_chunk(static_cast<uint64_t>(sync_us));
}

void handle_video_chunk_data() {
    String content_type = s_server->header("Content-Type");
    content_type.toLowerCase();
    if (content_type.startsWith("multipart/")) {
        video_chunk_fail("Multipart bodies are not supported");
        send_video_chunk_error();
        s_server->client().stop();
        return;
    }
    HTTPRaw &raw = s_server->raw();
    switch (raw.status) {
        case RAW_START: {
            // Fallback raw reads (RAW_WRITE) must not abort on a 1 s gap.
            s_server->set_client_timeout_ms(
                LOCAL_VIDEO_UPLOAD_BODY_IDLE_TIMEOUT_MS);
            const int content_length = s_server->clientContentLength();
            if (!begin_video_chunk() || !receive_video_chunk_body()) {
                drain_video_chunk_body(content_length);
            }
            // The body was consumed here (or abandoned), so WebServer skips
            // its byte-wise RAW_WRITE loop, calls RAW_END and then
            // handle_video_chunk_response sends exactly one reply.
            if (content_length > 0) {
                raw.totalSize = static_cast<std::size_t>(content_length);
            }
            break;
        }
        case RAW_WRITE:
            if (!write_video_chunk(raw.buf, raw.currentSize)) {
                send_video_chunk_error();
                s_server->client().stop();
            }
            break;
        case RAW_END:
            finish_video_chunk(raw);
            break;
        case RAW_ABORTED:
            video_chunk_fail("Video chunk upload was aborted", 400, true);
            break;
    }
}

void handle_video_chunk_response() {
    if (s_video_chunk.failed || !s_video_chunk.complete) {
        send_video_chunk_error();
    } else {
        JsonDocument document;
        document["success"] = true;
        document["sessionId"] = s_video_session.id;
        document["offset"] = s_video_session.committed_offset;
        String body;
        serializeJson(document, body);
        send_json(200, body);
    }
    reset_video_chunk_state();
}

bool request_has_video_session(const JsonDocument &request) {
    return request["sessionId"].is<const char *>() &&
        (s_video_session.active || s_video_session.complete ||
         s_video_session.cancelled) &&
        std::strcmp(request["sessionId"].as<const char *>(),
                    s_video_session.id) == 0;
}

void send_video_finalize_success(int status) {
    JsonDocument response;
    response["success"] = true;
    response["filename"] = s_video_session.filename;
    response["size"] = s_video_session.expected_bytes;
    String body;
    serializeJson(response, body);
    send_json(status, body);
}

void handle_video_upload_finalize() {
    JsonDocument request;
    if (!parse_video_upload_json(request)) return;
    if (!request_has_video_session(request)) {
        send_error(404, "Video upload session was not found");
        return;
    }
    if (s_video_session.cancelled) {
        send_error(404, "Video upload session was cancelled");
        return;
    }
    if (s_video_session.complete) {
        if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
            send_error(503, "SD card is busy");
            return;
        }
        File final_file = SD.open(s_video_session.final_path, FILE_READ);
        const bool committed = final_file && !final_file.isDirectory() &&
            static_cast<uint64_t>(final_file.size()) ==
                s_video_session.expected_bytes;
        final_file.close();
        sd_mutex_unlock();
        if (!committed) {
            send_error(500, "Committed video could not be verified");
            return;
        }
        publish_video_session_ui(false, true, false);
        if (!enqueue_catalog_refresh()) {
            publish_video_session_ui(false, false, true);
            return;
        }
        publish_video_session_ui(false, true, true);
        send_video_finalize_success(200);
        return;
    }
    if (s_video_session.committed_offset !=
        s_video_session.expected_bytes) {
        send_error(409, "Video upload is incomplete");
        return;
    }
    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    // Close the session descriptor with an fsync so every committed byte is
    // durable before it is verified and renamed.
    if (s_video_io.fd >= 0 && !sd_file_sync_and_close(s_video_io.fd)) {
        sd_mutex_unlock();
        send_error(503, "Could not durably persist video upload");
        return;
    }
    s_video_io.synced_offset = s_video_session.committed_offset;
    const int64_t hash_started_us = esp_timer_get_time();
    File input = SD.open(s_video_session.partial_path, FILE_READ);
    if (!input || input.isDirectory() ||
        static_cast<uint64_t>(input.size()) !=
            s_video_session.expected_bytes) {
        input.close();
        sd_mutex_unlock();
        send_error(500, "Could not read back partial video");
        return;
    }
    uint8_t digest[32];
    char digest_hex[65] = {};
    bool hash_complete = false;
    const bool running_hash = s_video_io.sha_initialized &&
        s_video_io.sha_valid;
    if (running_hash) {
        // Incremental hash of exactly the committed bytes; no 32 MB re-read.
        // finish() consumes the context, so a retried finalize re-hashes.
        s_video_io.sha_valid = false;
        hash_complete =
            mbedtls_sha256_finish_ret(&s_video_io.sha, digest) == 0;
    } else {
        // Running hash unavailable (offset was rewound after an SD error, or
        // a finalize retry): fall back to re-reading the whole file.
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        hash_complete = mbedtls_sha256_starts_ret(&sha, 0) == 0;
        uint8_t buffer[2048];
        uint64_t total_read = 0;
        while (hash_complete &&
               total_read < s_video_session.expected_bytes) {
            const std::size_t requested = static_cast<std::size_t>(
                std::min<uint64_t>(sizeof(buffer),
                    s_video_session.expected_bytes - total_read));
            const std::size_t bytes_read = input.read(buffer, requested);
            if (bytes_read == 0 ||
                mbedtls_sha256_update_ret(&sha, buffer, bytes_read) != 0) {
                hash_complete = false;
                break;
            }
            total_read += bytes_read;
        }
        hash_complete = hash_complete &&
            total_read == s_video_session.expected_bytes &&
            mbedtls_sha256_finish_ret(&sha, digest) == 0;
        mbedtls_sha256_free(&sha);
    }
    input.close();
    if (hash_complete) {
        bytes_to_hex(digest, sizeof(digest), digest_hex,
                     sizeof(digest_hex));
    }
    const int64_t hash_us = esp_timer_get_time() - hash_started_us;
    if (!hash_complete) {
        sd_mutex_unlock();
        send_error(500, "Could not verify partial video SHA-256");
        return;
    }
    if (!sha256_hex_equal(digest_hex, s_video_session.expected_sha256)) {
        sd_mutex_unlock();
        send_error(400, "Video SHA-256 does not match");
        return;
    }
    const bool destination_absent = !SD.exists(s_video_session.final_path);
    const bool renamed = destination_absent &&
        SD.rename(s_video_session.partial_path, s_video_session.final_path);
    sd_mutex_unlock();
    if (!destination_absent) {
        send_error(409, "A file with that filename already exists");
        return;
    }
    if (!renamed) {
        send_error(500, "Could not finalize media file");
        return;
    }
    const uint32_t upload_ms = millis() - s_video_io.started_ms;
    Serial.println("[video-upload] verified");
    end_video_session_io();
    s_video_session.active = false;
    s_video_session.complete = true;
    sync_upload_playback_hold();
    publish_video_session_ui(false, true, false);
    if (!enqueue_catalog_refresh()) {
        publish_video_session_ui(false, false, true);
        return;
    }
    publish_video_session_ui(false, true, true);
    send_video_finalize_success(201);
}

void handle_video_upload_cancel() {
    JsonDocument request;
    if (!parse_video_upload_json(request)) return;
    if (!request_has_video_session(request) || s_video_session.complete) {
        send_error(404, "Video upload session was not found");
        return;
    }
    if (s_video_session.cancelled) {
        send_json(200, "{\"success\":true}");
        return;
    }
    char cancelled_session_id[sizeof(s_video_session.id)] = {};
    copy_text(cancelled_session_id, sizeof(cancelled_session_id),
              s_video_session.id);
    if (!cancel_video_upload_session(cancelled_session_id,
                                     "cancelled video upload", true)) {
        send_error(500, "Could not remove partial video file");
        return;
    }
    send_json(200, "{\"success\":true}");
}

void handle_video_list() {
    if (!require_allowed_host()) {
        return;
    }
    std::vector<VideoEntry> entries;
    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    File directory = SD.open(VIDEO_DIRECTORY);
    if (!directory || !directory.isDirectory()) {
        directory.close();
        sd_mutex_unlock();
        send_error(500, "Video directory is unavailable");
        return;
    }
    File file = directory.openNextFile();
    while (file && entries.size() < CATALOG_MAX_FILES) {
        if (!file.isDirectory()) {
            std::string name = file.name();
            const MediaType media_type = file_catalog_media_type(name);
            if (media_type != MediaType::UNSUPPORTED) {
                const std::size_t slash = name.find_last_of('/');
                entries.push_back({
                    slash == std::string::npos ? name : name.substr(slash + 1),
                    static_cast<uint64_t>(file.size())});
            }
        }
        file.close();
        file = directory.openNextFile();
    }
    file.close();
    directory.close();
    sd_mutex_unlock();

    std::sort(entries.begin(), entries.end(),
              [](const VideoEntry &left, const VideoEntry &right) {
                  std::string a = left.filename;
                  std::string b = right.filename;
                  const auto lowercase = [](unsigned char value) {
                      return static_cast<char>(std::tolower(value));
                  };
                  std::transform(a.begin(), a.end(), a.begin(), lowercase);
                  std::transform(b.begin(), b.end(), b.begin(), lowercase);
                  return a == b ? left.filename < right.filename : a < b;
              });
    JsonDocument document;
    JsonArray videos = document.to<JsonArray>();
    for (const VideoEntry &entry : entries) {
        JsonObject video = videos.add<JsonObject>();
        video["filename"] = entry.filename;
        video["size"] = entry.size;
        video["type"] = file_catalog_is_image(entry.filename)
            ? "image"
            : "video";
    }
    String body;
    serializeJson(document, body);
    send_json(200, body);
}

void handle_settings_get() {
    if (!require_allowed_host()) {
        return;
    }
    AppSettingsSnapshot snapshot{};
    app_settings_get_snapshot(snapshot);

    char accent[7] = {};
    char text[7] = {};
    char dim[7] = {};
    rgb_hex(snapshot.accent, accent);
    rgb_hex(snapshot.text, text);
    rgb_hex(snapshot.dim, dim);

    JsonDocument document;
    document["brightness"] = snapshot.brightness;
    document["accent"] = accent;
    document["text"] = text;
    document["dim"] = dim;
    document["playMode"] = play_mode_api_name(snapshot.play_mode);
    document["sortDescending"] = snapshot.sort_descending;
    document["imageDuration"] = snapshot.image_duration_seconds;
    document["transition"] = transition_effect_api_name(snapshot.transition_effect);
    document["sleepTimeout"] = snapshot.sleep_timeout_minutes;
    document["nightModeEnabled"] = snapshot.night_mode_enabled;
    document["nightStartHour"] = snapshot.night_start_hour;
    document["nightEndHour"] = snapshot.night_end_hour;
    document["nightBrightness"] = snapshot.night_brightness;
    document["deviceEpoch"] = static_cast<uint32_t>(time(nullptr));
    document["videoCount"] = snapshot.video_count;
    document["sdStatus"] = sd_status_api_name(snapshot.sd_status);
    document["hotspot"] = wifi_web_mode() == WifiWebMode::HOTSPOT;
    document["firmwareVersion"] = FIRMWARE_VERSION_STRING;
    String body;
    serializeJson(document, body);
    send_json(200, body);
}

void handle_settings_brightness() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["value"].is<int>() || !document["persist"].is<bool>()) {
        send_error(400, "JSON body must contain integer value and boolean persist");
        return;
    }
    int value = document["value"].as<int>();
    const bool persist = document["persist"].as<bool>();
    if (value < 0 || value > 100) {
        send_error(400, "Brightness value must be an integer from 0 to 100");
        return;
    }
    if (value == 0) value = 3;
    enqueue_setting({AppSettingId::BRIGHTNESS,
                     static_cast<uint32_t>(value), persist});
}

void handle_settings_theme() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["role"].is<const char *>() ||
        !document["color"].is<const char *>() ||
        !document["persist"].is<bool>()) {
        send_error(400, "JSON body must contain role, color, and boolean persist");
        return;
    }

    const char *role = document["role"].as<const char *>();
    AppSettingId id;
    if (std::strcmp(role, "accent") == 0) {
        id = AppSettingId::THEME_SIGNATURE;
    } else if (std::strcmp(role, "text") == 0) {
        id = AppSettingId::THEME_TEXT;
    } else if (std::strcmp(role, "dim") == 0) {
        id = AppSettingId::THEME_DIM;
    } else {
        send_error(400, "Theme role must be accent, text, or dim");
        return;
    }

    uint32_t color = 0;
    if (!parse_rgb_hex(document["color"].as<const char *>(), color)) {
        send_error(400, "Theme color must be exactly 6 hexadecimal characters");
        return;
    }
    enqueue_setting({id, color, document["persist"].as<bool>()});
}

void handle_settings_play_mode() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["mode"].is<const char *>()) {
        send_error(400, "JSON body must contain a mode string");
        return;
    }

    const char *mode_name = document["mode"].as<const char *>();
    PlayMode mode;
    if (std::strcmp(mode_name, "sequential") == 0) {
        mode = PlayMode::SEQUENTIAL;
    } else if (std::strcmp(mode_name, "shuffle") == 0) {
        mode = PlayMode::SHUFFLE;
    } else if (std::strcmp(mode_name, "loop_one") == 0) {
        mode = PlayMode::LOOP_ONE;
    } else {
        send_error(400, "Play mode must be sequential, shuffle, or loop_one");
        return;
    }
    enqueue_setting({AppSettingId::PLAY_MODE,
                     static_cast<uint32_t>(mode), false});
}

void handle_settings_sort() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["descending"].is<bool>()) {
        send_error(400, "JSON body must contain boolean descending");
        return;
    }
    enqueue_setting({AppSettingId::SORT_DESCENDING,
                     document["descending"].as<bool>() ? 1U : 0U, false});
}

void handle_settings_image_duration() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["value"].is<int>() || !document["persist"].is<bool>()) {
        send_error(400, "JSON body must contain integer value and boolean persist");
        return;
    }
    const int value = document["value"].as<int>();
    if (value < IMAGE_DURATION_MIN_SECONDS ||
        value > IMAGE_DURATION_MAX_SECONDS) {
        send_error(400, "Image duration must be an integer from 1 to 60 seconds");
        return;
    }
    enqueue_setting({AppSettingId::IMAGE_DURATION,
                     static_cast<uint32_t>(value),
                     document["persist"].as<bool>()});
}

void handle_settings_transition() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["effect"].is<const char *>()) {
        send_error(400, "JSON body must contain an effect string");
        return;
    }
    const char *effect_name = document["effect"].as<const char *>();
    const TransitionEffect effect = transition_effect_from_api_name(effect_name);
    const bool persist = document["persist"].is<bool>()
        ? document["persist"].as<bool>()
        : true;
    enqueue_setting({AppSettingId::TRANSITION_EFFECT,
                     static_cast<uint32_t>(effect),
                     persist});
}

void handle_settings_sleep_timeout() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["minutes"].is<int>()) {
        send_error(400, "JSON body must contain integer minutes");
        return;
    }
    const int minutes = document["minutes"].as<int>();
    if (minutes < 0 || minutes > 360) {
        send_error(400, "Sleep timeout minutes must be from 0 to 360");
        return;
    }
    const bool persist = document["persist"].is<bool>()
        ? document["persist"].as<bool>()
        : true;
    enqueue_setting({AppSettingId::SLEEP_TIMEOUT,
                     static_cast<uint32_t>(minutes),
                     persist});
}

void handle_settings_night_mode() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["enabled"].is<bool>()) {
        send_error(400, "JSON body must contain boolean enabled");
        return;
    }
    const bool enabled = document["enabled"].as<bool>();
    const uint8_t start_h = document["startHour"].is<int>() ? static_cast<uint8_t>(document["startHour"].as<int>()) : 22;
    const uint8_t end_h = document["endHour"].is<int>() ? static_cast<uint8_t>(document["endHour"].as<int>()) : 7;
    const uint8_t night_bri = document["nightBrightness"].is<int>() ? static_cast<uint8_t>(document["nightBrightness"].as<int>()) : 10;
    const bool persist = document["persist"].is<bool>() ? document["persist"].as<bool>() : true;

    const char *zone = document["timeZone"].is<const char *>() ? document["timeZone"].as<const char *>() : nullptr;
    const uint32_t client_epoch = document["clientEpoch"].is<uint32_t>() ? document["clientEpoch"].as<uint32_t>() : 0;
    if (client_epoch != 0 || zone != nullptr) app_system_time_sync(client_epoch, zone);

    const uint32_t encoded = encode_night_mode_config(enabled, start_h, end_h, night_bri);
    enqueue_setting({AppSettingId::NIGHT_MODE_CONFIG, encoded, persist});
}

void handle_system_time_sync() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["epoch"].is<uint32_t>()) {
        send_error(400, "Missing epoch timestamp");
        return;
    }
    const uint32_t epoch = document["epoch"].as<uint32_t>();
    const char *zone = document["timeZone"].is<const char *>() ? document["timeZone"].as<const char *>() : nullptr;
    app_system_time_sync(epoch, zone);
    send_json(200, "{\"success\":true}");
}

void handle_settings_reset() {
    JsonDocument document;
    if (!begin_settings_mutation(document)) return;
    if (!document["confirm"].is<bool>() ||
        !document["confirm"].as<bool>()) {
        send_error(400, "Reset requires confirm to be boolean true");
        return;
    }
    enqueue_setting({AppSettingId::RESET_PREFERENCES, 0, false});
}

void handle_video_delete() {
    if (!require_allowed_host()) {
        return;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A small JSON request body is required");
        return;
    }
    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, s_server->arg("plain"));
    if (error || !document["filename"].is<const char *>()) {
        send_error(400, "JSON body must contain a filename string");
        return;
    }
    const char *filename = document["filename"];
    if (!valid_video_filename(filename)) {
        send_error(400, "Video filename is invalid");
        return;
    }
    char path[sizeof(VIDEO_DIRECTORY) +
              VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 2] = {};
    std::snprintf(path, sizeof(path), "%s/%s", VIDEO_DIRECTORY, filename);
    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    const bool exists = SD.exists(path);
    const bool removed = exists && SD.remove(path);
    sd_mutex_unlock();
    if (!exists) {
        send_error(404, "Video was not found");
        return;
    }
    if (!removed) {
        send_error(500, "Could not delete video");
        return;
    }
    if (!enqueue_catalog_refresh()) return;
    send_json(200, "{\"success\":true}");
}

void handle_video_rename() {
    if (!require_allowed_host()) {
        return;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A small JSON request body is required");
        return;
    }
    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, s_server->arg("plain"));
    if (error || !document["from"].is<const char *>() || !document["to"].is<const char *>()) {
        send_error(400, "JSON body must contain 'from' and 'to' filename strings");
        return;
    }
    const char *from_name = document["from"];
    const char *to_name = document["to"];
    if (!valid_video_filename(from_name) || !valid_video_filename(to_name)) {
        send_error(400, "Filename is invalid");
        return;
    }
    const MediaType from_type = file_catalog_media_type(from_name);
    const MediaType to_type = file_catalog_media_type(to_name);
    if (from_type != to_type) {
        send_error(400, "Cannot change media format extension");
        return;
    }
    char from_path[sizeof(VIDEO_DIRECTORY) + VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 2] = {};
    char to_path[sizeof(VIDEO_DIRECTORY) + VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 2] = {};
    std::snprintf(from_path, sizeof(from_path), "%s/%s", VIDEO_DIRECTORY, from_name);
    std::snprintf(to_path, sizeof(to_path), "%s/%s", VIDEO_DIRECTORY, to_name);

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    const bool from_exists = SD.exists(from_path);
    const bool to_exists = SD.exists(to_path);
    if (!from_exists) {
        sd_mutex_unlock();
        send_error(404, "Original file was not found");
        return;
    }
    if (to_exists && std::strcmp(from_path, to_path) != 0) {
        sd_mutex_unlock();
        send_error(409, "Target filename already exists");
        return;
    }
    const bool renamed = SD.rename(from_path, to_path);
    sd_mutex_unlock();

    if (!renamed) {
        send_error(500, "Could not rename file");
        return;
    }
    if (!enqueue_catalog_refresh()) return;
    send_json(200, "{\"success\":true}");
}

void handle_video_delete_batch() {
    if (!require_allowed_host()) {
        return;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A small JSON request body is required");
        return;
    }
    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, s_server->arg("plain"));
    if (error || !document["filenames"].is<JsonArray>()) {
        send_error(400, "JSON body must contain a filenames array");
        return;
    }
    JsonArray filenames = document["filenames"].as<JsonArray>();
    if (filenames.size() == 0) {
        send_json(200, "{\"success\":true,\"deleted\":0}");
        return;
    }

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    std::size_t deleted_count = 0;
    for (JsonVariant v : filenames) {
        if (!v.is<const char *>()) continue;
        const char *filename = v.as<const char *>();
        if (!valid_video_filename(filename)) continue;
        char path[sizeof(VIDEO_DIRECTORY) + VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 2] = {};
        std::snprintf(path, sizeof(path), "%s/%s", VIDEO_DIRECTORY, filename);
        if (SD.exists(path) && SD.remove(path)) {
            ++deleted_count;
        }
    }
    sd_mutex_unlock();

    if (!enqueue_catalog_refresh()) return;
    JsonDocument resp;
    resp["success"] = true;
    resp["deleted"] = deleted_count;
    String body;
    serializeJson(resp, body);
    send_json(200, body);
}

void handle_system_storage() {
    if (!require_allowed_host()) {
        return;
    }
    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    const uint64_t total_bytes = SD.totalBytes();
    const uint64_t used_bytes = SD.usedBytes();
    sd_mutex_unlock();

    const uint64_t free_bytes = total_bytes >= used_bytes ? total_bytes - used_bytes : 0;
    JsonDocument doc;
    doc["success"] = true;
    doc["totalBytes"] = total_bytes;
    doc["usedBytes"] = used_bytes;
    doc["freeBytes"] = free_bytes;
    String body;
    serializeJson(doc, body);
    send_json(200, body);
}

void handle_playback_play() {
    if (!require_allowed_host()) {
        return;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A small JSON request body is required");
        return;
    }
    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, s_server->arg("plain"));
    if (error || !document["filename"].is<const char *>()) {
        send_error(400, "JSON body must contain a filename string");
        return;
    }
    const char *filename = document["filename"];
    if (!valid_video_filename(filename)) {
        send_error(400, "Video filename is invalid");
        return;
    }
    if (!app_playback_trigger(filename)) {
        send_error(500, "Could not trigger playback");
        return;
    }
    send_json(200, "{\"success\":true}");
}

void handle_playback_control() {
    if (!require_allowed_host()) {
        return;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A small JSON request body is required");
        return;
    }
    JsonDocument document;
    const DeserializationError error =
        deserializeJson(document, s_server->arg("plain"));
    if (error || !document["action"].is<const char *>()) {
        send_error(400, "JSON body must contain an action string");
        return;
    }
    const char *action = document["action"];
    if (std::strcmp(action, "next") == 0) {
        app_playback_control(PlaybackCommand::NEXT);
    } else if (std::strcmp(action, "prev") == 0) {
        app_playback_control(PlaybackCommand::PREV);
    } else if (std::strcmp(action, "stop") == 0) {
        app_playback_control(PlaybackCommand::STOP);
    } else if (std::strcmp(action, "pause") == 0 || std::strcmp(action, "resume") == 0) {
        app_playback_control(PlaybackCommand::NONE);
    } else {
        send_error(400, "Unknown action");
        return;
    }
    send_json(200, "{\"success\":true}");
}

void handle_playback_status() {
    if (!require_allowed_host()) {
        return;
    }
    char filename[VIDEO_DOWNLOAD_MAX_FILENAME_LENGTH + 1] = {};
    int position = 0;
    int total = 0;
    bool playing = false;
    app_get_playback_status(filename, sizeof(filename), position, total, playing);

    JsonDocument doc;
    doc["success"] = true;
    doc["playing"] = playing;
    doc["filename"] = filename;
    doc["position"] = position;
    doc["total"] = total;
    String body;
    serializeJson(doc, body);
    send_json(200, body);
}

bool valid_playlist_id(const char *id) {
    if (id == nullptr || id[0] == '\0') return false;
    const std::size_t len = std::strlen(id);
    if (len > 32) return false;
    for (std::size_t i = 0; i < len; ++i) {
        const char c = id[i];
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

void handle_playlists_list() {
    if (!require_allowed_host()) {
        return;
    }
    Preferences storage;
    String active_id = "all";
    if (storage.begin("fm_player", true)) {
        active_id = storage.getString("playlist", "all");
        storage.end();
    }

    JsonDocument doc;
    doc["activeId"] = active_id;
    JsonArray list = doc["playlists"].to<JsonArray>();

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }

    if (!SD.exists(PLAYLIST_DIRECTORY)) {
        SD.mkdir(PLAYLIST_DIRECTORY);
    }

    // Recover any interrupted playlist transaction before the listing pass so
    // hidden .bak restores surface as data instead of vanishing silently.
    if (!discover_playlist_transaction_artifacts()) {
        sd_mutex_unlock();
        send_error(500, "Playlist transaction recovery failed");
        return;
    }

    File dir = SD.open(PLAYLIST_DIRECTORY);
    if (!dir || !dir.isDirectory()) {
        dir.close();
        sd_mutex_unlock();
        send_error(500, "Playlist directory is unavailable");
        return;
    }

    bool corrupted = false;
    char corrupted_name[80] = {};
    File file = dir.openNextFile();
    while (file && !corrupted) {
        if (!file.isDirectory()) {
            String fname = file.name();
            if (fname.endsWith(".json")) {
                JsonDocument plDoc;
                const DeserializationError error =
                    deserializeJson(plDoc, file);
                if (error || !plDoc.is<JsonObject>() ||
                    !plDoc["items"].is<JsonArray>()) {
                    corrupted = true;
                    std::snprintf(corrupted_name,
                                  sizeof(corrupted_name), "%s",
                                  fname.c_str());
                } else {
                    // Round-trip every stored field instead of projecting
                    // only id/name/items; count is derived and replaced.
                    JsonObject entry = list.add<JsonObject>();
                    entry.set(plDoc.as<JsonObject>());
                    if (!entry["id"].is<const char *>() ||
                        entry["id"].as<String>().length() == 0) {
                        entry["id"] =
                            fname.substring(0, fname.length() - 5);
                    }
                    if (!entry["name"].is<const char *>() ||
                        entry["name"].as<String>().length() == 0) {
                        entry["name"] = entry["id"].as<String>();
                    }
                    entry["count"] =
                        plDoc["items"].as<JsonArray>().size();
                }
            }
        }
        file.close();
        // Once corruption is flagged the loop must stop without opening
        // another File; otherwise that next handle would leak on exit.
        if (!corrupted) {
            file = dir.openNextFile();
        }
    }
    dir.close();
    sd_mutex_unlock();

    if (corrupted) {
        char message[112];
        std::snprintf(message, sizeof(message),
                      "Stored playlist '%s' is corrupted", corrupted_name);
        send_error(500, message);
        return;
    }

    String body;
    serializeJson(doc, body);
    send_json(200, body);
}

void handle_playlists_save() {
    if (!require_allowed_host()) {
        return;
    }
    if (s_server->clientContentLength() <= 0 ||
        s_server->clientContentLength() >
            static_cast<int>(LOCAL_SERVER_MAX_JSON_BODY_LENGTH) ||
        !s_server->hasArg("plain")) {
        send_error(400, "A valid JSON request body is required");
        return;
    }
    JsonDocument doc;
    const DeserializationError error =
        deserializeJson(doc, s_server->arg("plain"));
    if (error || !doc["id"].is<const char *>() || !doc["name"].is<const char *>() || !doc["items"].is<JsonArray>()) {
        send_error(400, "JSON body must contain id, name, and items array");
        return;
    }
    const char *id = doc["id"];
    if (!valid_playlist_id(id)) {
        send_error(400, "Invalid playlist ID");
        return;
    }

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    if (!SD.exists(PLAYLIST_DIRECTORY)) {
        SD.mkdir(PLAYLIST_DIRECTORY);
    }
    char path[128] = {};
    std::snprintf(path, sizeof(path), "%s/%s.json", PLAYLIST_DIRECTORY, id);
    if (!replace_sd_json_atomically(path, doc)) {
        sd_mutex_unlock();
        send_error(500, "Could not persist playlist file");
        return;
    }
    sd_mutex_unlock();

    send_json(200, "{\"success\":true}");
}

void handle_playlists_delete() {
    if (!require_allowed_host()) {
        return;
    }
    if (!s_server->hasArg("plain")) {
        send_error(400, "JSON body required");
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, s_server->arg("plain")) || !doc["id"].is<const char *>()) {
        send_error(400, "JSON body must contain id");
        return;
    }
    const char *id = doc["id"];
    if (!valid_playlist_id(id)) {
        send_error(400, "Invalid playlist ID");
        return;
    }

    char path[128] = {};
    std::snprintf(path, sizeof(path), "%s/%s.json", PLAYLIST_DIRECTORY, id);

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    if (SD.exists(path)) {
        SD.remove(path);
    }
    sd_mutex_unlock();

    Preferences storage;
    if (storage.begin("fm_player", false)) {
        String active = storage.getString("playlist", "all");
        if (active == id) {
            storage.putString("playlist", "all");
            enqueue_catalog_refresh();
        }
        storage.end();
    }

    send_json(200, "{\"success\":true}");
}

void handle_playlists_activate() {
    if (!require_allowed_host()) {
        return;
    }
    if (!s_server->hasArg("plain")) {
        send_error(400, "JSON body required");
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, s_server->arg("plain")) || !doc["id"].is<const char *>()) {
        send_error(400, "JSON body must contain id");
        return;
    }
    const char *id = doc["id"];
    if (std::strcmp(id, "all") != 0 && !valid_playlist_id(id)) {
        send_error(400, "Invalid playlist ID");
        return;
    }

    Preferences storage;
    if (storage.begin("fm_player", false)) {
        storage.putString("playlist", id);
        storage.end();
    }
    enqueue_catalog_refresh();

    JsonDocument resp;
    resp["success"] = true;
    resp["activeId"] = id;
    String body;
    serializeJson(resp, body);
    send_json(200, body);
}

void handle_playlists_play_selected() {
    if (!require_allowed_host()) {
        return;
    }
    if (!s_server->hasArg("plain")) {
        send_error(400, "JSON body required");
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, s_server->arg("plain")) || !doc["items"].is<JsonArray>()) {
        send_error(400, "JSON body must contain items array");
        return;
    }
    JsonArray items = doc["items"].as<JsonArray>();
    if (items.size() == 0) {
        send_error(400, "At least one item required");
        return;
    }

    JsonDocument plDoc;
    plDoc["id"] = "_quick";
    plDoc["name"] = "Selection";
    plDoc["items"] = items;

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    if (!SD.exists(PLAYLIST_DIRECTORY)) {
        SD.mkdir(PLAYLIST_DIRECTORY);
    }
    char path[128] = {};
    std::snprintf(path, sizeof(path), "%s/_quick.json", PLAYLIST_DIRECTORY);
    if (!replace_sd_json_atomically(path, plDoc)) {
        sd_mutex_unlock();
        send_error(500, "Could not persist selection playlist");
        return;
    }
    sd_mutex_unlock();

    Preferences storage;
    if (storage.begin("fm_player", false)) {
        storage.putString("playlist", "_quick");
        storage.end();
    }
    enqueue_catalog_refresh();

    const char *first_file = items[0];
    if (first_file != nullptr && first_file[0] != '\0') {
        app_playback_trigger(first_file);
    }

    send_json(200, "{\"success\":true,\"activeId\":\"_quick\"}");
}

constexpr char kThemeCollectionPath[] = "/themes.json";

// Reads the theme collection while the caller holds the SD mutex. Always
// guarantees the documented {"themes":[]} API shape, including when the
// collection file does not exist yet. Returns false when an existing
// collection file cannot be opened, parsed, or lacks the {"themes":[...]}
// schema; callers must treat that as corruption instead of silently
// overwriting or hiding it. The file is always closed.
bool load_theme_collection_checked(const char *path,
                                   JsonDocument &collection) {
    JsonArray list = collection["themes"].to<JsonArray>();
    if (!SD.exists(path)) return true;
    File f = SD.open(path, FILE_READ);
    if (!f) {
        Serial.println("[local-server] cannot open theme collection");
        return false;
    }
    JsonDocument stored;
    const DeserializationError error = deserializeJson(stored, f);
    f.close();
    if (error || !stored.is<JsonObject>() ||
        !stored["themes"].is<JsonArray>()) {
        Serial.println("[local-server] invalid theme collection");
        return false;
    }
    for (JsonObject obj : stored["themes"].as<JsonArray>()) {
        list.add(obj);
    }
    return true;
}

void handle_themes_list() {
    if (!require_allowed_host()) {
        return;
    }
    JsonDocument doc;

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }
    if (!recover_sd_json_transaction(kThemeCollectionPath)) {
        sd_mutex_unlock();
        send_error(500, "Theme collection recovery failed");
        return;
    }
    if (!load_theme_collection_checked(kThemeCollectionPath, doc)) {
        sd_mutex_unlock();
        send_error(500, "Theme collection is corrupted");
        return;
    }
    sd_mutex_unlock();

    String body;
    serializeJson(doc, body);
    send_json(200, body);
}

void handle_themes_save() {
    if (!require_allowed_host()) {
        return;
    }
    if (!s_server->hasArg("plain")) {
        send_error(400, "Missing JSON payload");
        return;
    }
    JsonDocument req;
    if (deserializeJson(req, s_server->arg("plain"))) {
        send_error(400, "Invalid JSON payload");
        return;
    }
    const char *name = req["name"] | "";
    const char *accent = req["accent"] | "";
    const char *text = req["text"] | "";
    const char *dim = req["dim"] | "";
    if (name[0] == '\0' || accent[0] == '\0') {
        send_error(400, "Missing theme fields");
        return;
    }

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }

    JsonDocument doc;
    if (!recover_sd_json_transaction(kThemeCollectionPath)) {
        sd_mutex_unlock();
        send_error(500, "Theme collection recovery failed");
        return;
    }
    if (!load_theme_collection_checked(kThemeCollectionPath, doc)) {
        sd_mutex_unlock();
        send_error(500, "Existing theme collection is corrupted");
        return;
    }
    JsonArray list = doc["themes"].to<JsonArray>();

    bool updated = false;
    for (JsonObject obj : list) {
        if (obj["name"].is<const char *>() && std::strcmp(obj["name"].as<const char *>(), name) == 0) {
            obj["accent"] = accent;
            obj["text"] = text;
            obj["dim"] = dim;
            updated = true;
            break;
        }
    }
    if (!updated) {
        JsonObject obj = list.add<JsonObject>();
        obj["name"] = name;
        obj["accent"] = accent;
        obj["text"] = text;
        obj["dim"] = dim;
    }

    if (!replace_sd_json_atomically(kThemeCollectionPath, doc)) {
        sd_mutex_unlock();
        send_error(500, "Could not persist theme collection");
        return;
    }
    sd_mutex_unlock();

    String body;
    serializeJson(doc, body);
    send_json(200, body);
}

void handle_themes_delete() {
    if (!require_allowed_host()) {
        return;
    }
    if (!s_server->hasArg("plain")) {
        send_error(400, "Missing JSON payload");
        return;
    }
    JsonDocument req;
    if (deserializeJson(req, s_server->arg("plain"))) {
        send_error(400, "Invalid JSON payload");
        return;
    }
    const char *name = req["name"] | "";
    if (name[0] == '\0') {
        send_error(400, "Missing theme name");
        return;
    }

    if (!sd_mutex_lock(LOCAL_SERVER_SD_LOCK_TIMEOUT_MS)) {
        send_error(503, "SD card is busy");
        return;
    }

    JsonDocument loaded;
    if (!recover_sd_json_transaction(kThemeCollectionPath)) {
        sd_mutex_unlock();
        send_error(500, "Theme collection recovery failed");
        return;
    }
    if (!load_theme_collection_checked(kThemeCollectionPath, loaded)) {
        sd_mutex_unlock();
        send_error(500, "Existing theme collection is corrupted");
        return;
    }
    JsonDocument doc;
    JsonArray list = doc["themes"].to<JsonArray>();
    for (JsonObject obj : loaded["themes"].as<JsonArray>()) {
        if (obj["name"].is<const char *>() && std::strcmp(obj["name"].as<const char *>(), name) != 0) {
            list.add(obj);
        }
    }

    if (!replace_sd_json_atomically(kThemeCollectionPath, doc)) {
        sd_mutex_unlock();
        send_error(500, "Could not persist theme collection");
        return;
    }
    sd_mutex_unlock();

    String body;
    serializeJson(doc, body);
    send_json(200, body);
}

bool valid_static_path(const String &path) {
    bool has_embedded_nul = false;
    for (unsigned int i = 0; i < path.length(); ++i) {
        if (path.charAt(i) == '\0') {
            has_embedded_nul = true;
            break;
        }
    }
    if (path.length() == 0 || path[0] != '/' ||
        path.length() > LOCAL_SERVER_MAX_STATIC_PATH_LENGTH ||
        path.indexOf('\\') >= 0 || has_embedded_nul) {
        return false;
    }
    int segment_start = 1;
    while (segment_start <= static_cast<int>(path.length())) {
        int slash = path.indexOf('/', segment_start);
        if (slash < 0) slash = path.length();
        const String segment = path.substring(segment_start, slash);
        if (segment == "." || segment == "..") return false;
        segment_start = slash + 1;
    }
    return true;
}

void handle_static_file() {
    if (s_server->method() != HTTP_GET) {
        send_error(404, "Not found");
        return;
    }
    String request_path = WebServer::urlDecode(s_server->uri());
    if (request_path == "/") request_path = "/index.html";
    else if (request_path == "/upload") request_path = "/upload.html";
    else if (request_path == "/settings") request_path = "/settings.html";
    if (!valid_static_path(request_path)) {
        send_error(400, "Invalid path");
        return;
    }
    // Serve one coherent, firmware-versioned UI before taking any SD lock.
    // A missing/busy card or an outdated /www must never break core modules.
    const EmbeddedWebAsset *asset =
        embedded_web_find_asset(request_path.c_str());
    if (asset) {
        s_server->sendHeader("Cache-Control", "no-store");
        s_server->sendHeader("X-Content-Type-Options", "nosniff");
        s_server->sendHeader("X-Framini-Web-Bundle", embedded_web_source_hash);
        s_server->send_P(
            200, asset->content_type,
            reinterpret_cast<PGM_P>(asset->data), asset->length);
        return;
    }
    send_error(404, "Not found");
}

void network_setup() {
    if (wifi_web_mode() != WifiWebMode::HOTSPOT) {
        send_error(403, "Use the private hotspot to manage networks");
        return;
    }
    JsonDocument body;
    if (!begin_settings_mutation(body)) return;
    if (body["forgetAll"].is<bool>() && body["forgetAll"].as<bool>() && body.size() == 1) {
        if (!wifi_forget_all()) send_error(500, "Could not forget the saved networks");
        else send_json(200, "{\"success\":true}");
        return;
    }
    if (!body["ssid"].is<const char *>() || !body["password"].is<const char *>() ||
        !body["remove"].is<bool>()) {
        send_error(400, "Invalid network fields");
        return;
    }
    if (!wifi_edit_network(body["ssid"], body["password"], body["remove"])) {
        send_error(400, "Check the network, password and five-network limit");
        return;
    }
    send_json(200, "{\"success\":true}");
}

// Authenticate before any handler, including each streaming upload callback.
// The hotspot already requires its own random WPA passphrase. LAN credentials
// are temporary and are shown only on the physical display.
using Handler = void (*)();
auto guarded(Handler handler, bool streaming = false) -> std::function<void()> {
    return [handler, streaming]() {
        if (!require_allowed_host()) {
            if (streaming) s_server->client().stop();
            return;
        }
        const WifiWebMode mode = wifi_web_mode();
        if (mode != WifiWebMode::HOTSPOT &&
            !(mode == WifiWebMode::LAN && wifi_session_code()[0] &&
              s_server->authenticate("frame", wifi_session_code()))) {
            s_server->requestAuthentication(BASIC_AUTH, "Framini");
            if (streaming) s_server->client().stop();
            return;
        }
        if (s_server->method() == HTTP_POST || s_server->uri() == "/")
            wifi_web_note_activity();
        handler();
    };
}

void register_routes() {
    const char *collected_headers[] = {
        "Content-Type",
        "Origin",
        "Sec-Fetch-Site",
        "X-Upload-Session",
        "X-Upload-Offset",
    };
    s_server->collectHeaders(collected_headers,
                             sizeof(collected_headers) /
                                 sizeof(collected_headers[0]));
    s_server->on("/api/network", HTTP_POST, guarded(network_setup));
    s_server->on("/api/videos", HTTP_GET, guarded(handle_video_list));
    s_server->on("/api/videos/delete", HTTP_POST, guarded(handle_video_delete));
    s_server->on("/api/videos/delete-batch", HTTP_POST, guarded(handle_video_delete_batch));
    s_server->on("/api/videos/rename", HTTP_POST, guarded(handle_video_rename));
    s_server->on("/api/system/storage", HTTP_GET, guarded(handle_system_storage));
    s_server->on("/api/playback/play", HTTP_POST, guarded(handle_playback_play));
    s_server->on("/api/playback/control", HTTP_POST, guarded(handle_playback_control));
    s_server->on("/api/playback/status", HTTP_GET, guarded(handle_playback_status));
    s_server->on("/api/playlists", HTTP_GET, guarded(handle_playlists_list));
    s_server->on("/api/playlists/save", HTTP_POST, guarded(handle_playlists_save));
    s_server->on("/api/playlists/delete", HTTP_POST, guarded(handle_playlists_delete));
    s_server->on("/api/playlists/activate", HTTP_POST, guarded(handle_playlists_activate));
    s_server->on("/api/playlists/play-selected", HTTP_POST, guarded(handle_playlists_play_selected));
    s_server->on("/api/themes", HTTP_GET, guarded(handle_themes_list));
    s_server->on("/api/themes/save", HTTP_POST, guarded(handle_themes_save));
    s_server->on("/api/themes/delete", HTTP_POST, guarded(handle_themes_delete));
    s_server->on("/api/settings", HTTP_GET, guarded(handle_settings_get));
    s_server->on("/api/settings/brightness", HTTP_POST,
                 guarded(handle_settings_brightness));
    s_server->on("/api/settings/theme", HTTP_POST, guarded(handle_settings_theme));
    s_server->on("/api/settings/play-mode", HTTP_POST,
                 guarded(handle_settings_play_mode));
    s_server->on("/api/settings/sort", HTTP_POST, guarded(handle_settings_sort));
    s_server->on("/api/settings/image-duration", HTTP_POST,
                 guarded(handle_settings_image_duration));
    s_server->on("/api/settings/transition", HTTP_POST,
                 guarded(handle_settings_transition));
    s_server->on("/api/settings/sleep-timeout", HTTP_POST,
                 guarded(handle_settings_sleep_timeout));
    s_server->on("/api/settings/night-mode", HTTP_POST,
                 guarded(handle_settings_night_mode));
    s_server->on("/api/system/time", HTTP_POST, guarded(handle_system_time_sync));
    s_server->on("/api/settings/reset", HTTP_POST, guarded(handle_settings_reset));
    s_server->on("/upload", HTTP_POST, guarded(handle_upload_response),
                 guarded(handle_upload_data, true));
    s_server->on("/api/videos/upload/start", HTTP_POST,
                 guarded(handle_video_upload_start));
    s_server->on("/api/videos/upload/chunk", HTTP_POST,
                 guarded(handle_video_chunk_response), guarded(handle_video_chunk_data, true));
    s_server->on("/api/videos/upload/finalize", HTTP_POST,
                 guarded(handle_video_upload_finalize));
    s_server->on("/api/videos/upload/cancel", HTTP_POST,
                 guarded(handle_video_upload_cancel));
    s_server->onNotFound(guarded(handle_static_file));
}
}  // namespace

bool local_upload_server_begin() {
    if (s_started) return true;
    s_server.reset(new (std::nothrow) LocalWebServer(LOCAL_SERVER_PORT));
    if (!s_server) {
        Serial.println("[local-server] could not allocate WebServer");
        return false;
    }
    register_routes();
    if (wifi_web_mode() == WifiWebMode::LAN && MDNS.begin(wifi_get_mdns_hostname()))
        MDNS.addService("http", "tcp", LOCAL_SERVER_PORT);
    s_server->begin();
    s_started = true;
    return true;
}

void local_upload_server_stop() {
    if (!s_started && !s_server) return;
    if (s_server) s_server->client().stop();
    if (s_upload.file_seen || s_upload.active) {
        upload_fail("Local upload server stopped");
    }
    reset_upload_state();
    reset_video_chunk_state();
    close_video_session_file_guarded();
    if (s_video_session.active) {
        remove_sd_file(s_video_session.partial_path,
                       "interrupted video upload");
        publish_video_session_ui(false, false, true);
    }
    end_video_session_io();
    s_video_session = VideoUploadSession{};
    sync_upload_playback_hold();
    if (s_server) s_server->stop();
    s_server.reset();
    MDNS.end();
    s_started = false;
    Serial.println("[local-server] stopped");
}

void local_upload_server_handle_client() {
    if (s_started && s_server && wifi_local_http_begin()) {
        expire_idle_video_upload_session();
        s_server->handleClient();
        wifi_local_http_end();
    }
}
