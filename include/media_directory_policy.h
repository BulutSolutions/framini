#pragma once

// Startup boundary only: never format a card or replace an existing path.
// Kept filesystem-independent so empty-card and collision cases are testable.
template <typename Filesystem>
bool ensure_media_directory(Filesystem &filesystem, const char *path) {
    if (!filesystem.exists(path) && !filesystem.mkdir(path)) return false;
    auto directory = filesystem.open(path);
    const bool available = directory && directory.isDirectory();
    directory.close();
    return available;
}
