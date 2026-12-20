#pragma once
#include <cstdint>

// Coordinates are relative to a contiguous RGB565 strip. Negative y clips at row 0.
void cinema_title(uint16_t *pixels, int width, int height, int x, int y,
                  int max_width, const char *path, bool big_endian);
