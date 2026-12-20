#pragma once

#include "file_catalog.h"
#include <cstddef>
#include <cstdint>

enum class BrowserAction {
    NONE,
    SELECT_FILE,
    PREVIEW,
    OPEN_SETTINGS,
    REFRESH,
    RETRY_MOUNT
};

struct BrowserHit {
    BrowserAction action;
    std::size_t file_index;
};

class BrowserUi {
public:
    void showCatalog(const FileCatalog &catalog);
    void showFilePressed(const FileCatalog &catalog, std::size_t file_index);
    void showMountError();
    void showCatalogError();
    BrowserHit hitTest(int16_t x, int16_t y, const FileCatalog &catalog) const;
    bool primaryActionHit(int16_t x, int16_t y) const;
    int selected() const { return selected_index_; }
    void remember(int index) { selected_index_ = index; }
    void select(const FileCatalog &catalog, int index);
    void resetScroll();
    void updateClock();
    void updateBattery();

private:
    int first_ = 0;
    int selected_index_ = 0;
};
