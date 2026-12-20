#pragma once

#include <cstddef>
#include <string>
#include <vector>

enum class MediaType {
    VIDEO,
    IMAGE,
    UNSUPPORTED,
};

MediaType file_catalog_media_type(const std::string &path);
bool file_catalog_is_avi(const std::string &path);
bool file_catalog_is_image(const std::string &path);
bool file_catalog_is_supported(const std::string &path);
std::vector<std::string> file_catalog_filter_sort(
    const std::vector<std::string> &paths, std::size_t cap);

class FileCatalog {
public:
    bool scan(const std::string &active_playlist = "");
    void clear();
    void setEntriesForTest(const std::vector<std::string> &paths);
    std::size_t size() const;
    bool empty() const;
    const std::string &at(std::size_t index) const;
    MediaType typeAt(std::size_t index) const;
    std::size_t pageCount(std::size_t rows_per_page) const;
    void setSortDescending(bool descending);
    const std::string &activePlaylistName() const { return active_playlist_name_; }

private:
    std::vector<std::string> entries_;
    std::string active_playlist_name_;
};
