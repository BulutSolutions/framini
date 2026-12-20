#include "file_catalog.h"

#include <algorithm>
#include <cctype>

#ifdef ARDUINO
#include "config.h"
#include "sd_mutex.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <SD.h>
#endif

namespace {
struct CaseInsensitiveAsciiLess {
    bool operator()(const std::string &a, const std::string &b) const {
        const std::size_t len_a = a.size();
        const std::size_t len_b = b.size();
        const std::size_t min_len = std::min(len_a, len_b);
        for (std::size_t i = 0; i < min_len; ++i) {
            const unsigned char ca = static_cast<unsigned char>(a[i]);
            const unsigned char cb = static_cast<unsigned char>(b[i]);
            const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + 32) : ca;
            const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + 32) : cb;
            if (la != lb) return la < lb;
        }
        if (len_a != len_b) return len_a < len_b;
        return a < b;
    }
};

struct CaseInsensitiveAsciiGreater {
    bool operator()(const std::string &a, const std::string &b) const {
        const std::size_t len_a = a.size();
        const std::size_t len_b = b.size();
        const std::size_t min_len = std::min(len_a, len_b);
        for (std::size_t i = 0; i < min_len; ++i) {
            const unsigned char ca = static_cast<unsigned char>(a[i]);
            const unsigned char cb = static_cast<unsigned char>(b[i]);
            const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + 32) : ca;
            const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + 32) : cb;
            if (la != lb) return la > lb;
        }
        if (len_a != len_b) return len_a > len_b;
        return a > b;
    }
};
}

MediaType file_catalog_media_type(const std::string &path) {
    if (path.empty()) return MediaType::UNSUPPORTED;
    const std::size_t slash = path.find_last_of('/');
    const std::size_t basename_start =
        slash == std::string::npos ? 0 : slash + 1;
    if (basename_start >= path.size() || path[basename_start] == '.') {
        return MediaType::UNSUPPORTED;
    }
    const std::size_t len = path.size() - basename_start;
    if (len <= 4) return MediaType::UNSUPPORTED;

    const char *data = path.data();
    const std::size_t total_len = path.size();
    const char *ext4 = data + total_len - 4;
    if (ext4[0] == '.') {
        const char c1 = static_cast<char>(ext4[1] | 0x20);
        const char c2 = static_cast<char>(ext4[2] | 0x20);
        const char c3 = static_cast<char>(ext4[3] | 0x20);
        if (c1 == 'a' && c2 == 'v' && c3 == 'i') return MediaType::VIDEO;
        if (c1 == 'j' && c2 == 'p' && c3 == 'g') return MediaType::IMAGE;
    }
    if (len > 5) {
        const char *ext5 = data + total_len - 5;
        if (ext5[0] == '.') {
            const char c1 = static_cast<char>(ext5[1] | 0x20);
            const char c2 = static_cast<char>(ext5[2] | 0x20);
            const char c3 = static_cast<char>(ext5[3] | 0x20);
            const char c4 = static_cast<char>(ext5[4] | 0x20);
            if (c1 == 'j' && c2 == 'p' && c3 == 'e' && c4 == 'g') return MediaType::IMAGE;
        }
    }
    return MediaType::UNSUPPORTED;
}

bool file_catalog_is_avi(const std::string &path) {
    return file_catalog_media_type(path) == MediaType::VIDEO;
}

bool file_catalog_is_image(const std::string &path) {
    return file_catalog_media_type(path) == MediaType::IMAGE;
}

bool file_catalog_is_supported(const std::string &path) {
    return file_catalog_media_type(path) != MediaType::UNSUPPORTED;
}

std::vector<std::string> file_catalog_filter_sort(
    const std::vector<std::string> &paths, std::size_t cap) {
    std::vector<std::string> result;
    result.reserve(paths.size());
    for (const auto &path : paths) {
        if (file_catalog_is_supported(path)) result.push_back(path);
    }
    std::sort(result.begin(), result.end(), CaseInsensitiveAsciiLess{});
    if (result.size() > cap) result.resize(cap);
    return result;
}

bool FileCatalog::scan(const std::string &active_playlist) {
#ifdef ARDUINO
    std::vector<std::string> found;
    if (!sd_mutex_lock(1000)) {
        entries_.clear();
        Serial.println("[catalog] SD lock timeout while scanning /videos");
        return false;
    }
    File directory = SD.open(VIDEO_DIRECTORY);
    if (!directory || !directory.isDirectory()) {
        directory.close();
        sd_mutex_unlock();
        entries_.clear();
        Serial.printf("[catalog] cannot open %s\n", VIDEO_DIRECTORY);
        return false;
    }
    File file = directory.openNextFile();
    while (file && found.size() < CATALOG_MAX_FILES) {
        if (!file.isDirectory()) {
            std::string name = file.name();
            if (!name.empty() && name.front() != '/') {
                name = std::string(VIDEO_DIRECTORY) + "/" + name;
            }
            if (file_catalog_is_supported(name)) found.push_back(name);
        }
        file.close();
        file = directory.openNextFile();
    }
    file.close();
    directory.close();

    // If an active playlist is set (and not "all"), filter by playlist items
    active_playlist_name_.clear();
    if (!active_playlist.empty() && active_playlist != "all") {
        char pl_path[128] = {};
        std::snprintf(pl_path, sizeof(pl_path), "%s/%s.json", PLAYLIST_DIRECTORY, active_playlist.c_str());
        if (SD.exists(pl_path)) {
            File pl_file = SD.open(pl_path, FILE_READ);
            if (pl_file) {
                JsonDocument doc;
                const DeserializationError err = deserializeJson(doc, pl_file);
                pl_file.close();
                if (!err) {
                    if (doc["name"].is<const char *>()) {
                        active_playlist_name_ = doc["name"].as<const char *>();
                    } else if (active_playlist == "_quick") {
                        active_playlist_name_ = "Selected";
                    } else {
                        active_playlist_name_ = active_playlist;
                    }
                    if (doc["items"].is<JsonArray>()) {
                        std::vector<std::string> filtered;
                        for (JsonVariant item : doc["items"].as<JsonArray>()) {
                            if (!item.is<const char *>()) continue;
                            const char *item_name = item.as<const char *>();
                            std::string full_path = item_name;
                            if (!full_path.empty() && full_path.front() != '/') {
                                full_path = std::string(VIDEO_DIRECTORY) + "/" + full_path;
                            }
                            for (const auto &f : found) {
                                if (f == full_path) {
                                    filtered.push_back(f);
                                    break;
                                }
                            }
                        }
                        if (!filtered.empty()) {
                            found = filtered;
                        }
                    }
                }
            }
        }
    }

    sd_mutex_unlock();
    entries_ = file_catalog_filter_sort(found, CATALOG_MAX_FILES);
    Serial.printf("[catalog] %u media file(s)\n", static_cast<unsigned>(entries_.size()));
    return true;
#else
    entries_.clear();
    active_playlist_name_.clear();
    return false;
#endif
}

void FileCatalog::clear() {
    entries_.clear();
    active_playlist_name_.clear();
}

void FileCatalog::setEntriesForTest(const std::vector<std::string> &paths) {
    entries_ = paths;
}

std::size_t FileCatalog::size() const { return entries_.size(); }
bool FileCatalog::empty() const { return entries_.empty(); }
const std::string &FileCatalog::at(std::size_t index) const { return entries_.at(index); }
MediaType FileCatalog::typeAt(std::size_t index) const {
    return file_catalog_media_type(entries_.at(index));
}

std::size_t FileCatalog::pageCount(std::size_t rows_per_page) const {
    if (rows_per_page == 0 || entries_.empty()) return 0;
    return (entries_.size() + rows_per_page - 1) / rows_per_page;
}

void FileCatalog::setSortDescending(bool descending) {
    if (descending) {
        std::sort(entries_.begin(), entries_.end(), CaseInsensitiveAsciiGreater{});
    } else {
        std::sort(entries_.begin(), entries_.end(), CaseInsensitiveAsciiLess{});
    }
}
