#pragma once
#include "file_catalog.h"

// The single UI task owns this RGB565 backing store. The player never uses it.
namespace cinema {
constexpr int kVisible = 5;
constexpr int kPitch = 91;
constexpr int kStripTop = 354;
void invalidate();
const uint16_t *compose(const FileCatalog &catalog, int first, int selected);
}
