#include "cinema_title.h"
#include "ui_theme.h"
#include <cstring>

namespace {
struct Glyph {
    uint16_t code, offset;
    uint8_t width, height;
    int8_t left, top;
    uint8_t advance;
};
#include "cinema_display.inc"

const Glyph &glyph(uint32_t code) {
    unsigned lo = 0, hi = sizeof(glyphs) / sizeof(Glyph);
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (code == glyphs[mid].code) return glyphs[mid];
        if (code < glyphs[mid].code) hi = mid;
        else lo = mid + 1;
    }
    return glyphs['?' - ' '];
}

uint32_t next_code(const char *&p, const char *end) {
    unsigned c = static_cast<uint8_t>(*p++);
    if (c < 128) return c == '_' ? ' ' : c;
    if (c < 194 || c > 244) return '?';
    int left = c < 224 ? 1 : (c < 240 ? 2 : 3);
    c &= 63 >> left;
    while (left--) {
        if (p == end || (*p & 192) != 128) return '?';
        c = c * 64 + (*p++ & 63);
    }
    return c;
}
}

void cinema_title(uint16_t *pixels, int width, int height, int x, int y,
                  int max_width, const char *path, bool big_endian) {
    if (!path || !pixels || y >= height || y + 46 <= 0) return;
    const char *p = std::strrchr(path, '/');
    p = p ? p + 1 : path;
    const char *end = std::strrchr(p, '.');
    if (!end || end == p) end = p + std::strlen(p);
    const int right = x + max_width;
    const Glyph &dots = glyph(0x2026);
    const uint16_t ink = ui_theme_text_primary_rgb565();
    const Glyph *line[64];
    int n = 0, length = 0;
    while (p < end) {
        const Glyph &g = glyph(next_code(p, end));
        if (length + g.advance > max_width || n == 63) {
            while (n && length + dots.advance > max_width) length -= line[--n]->advance;
            line[n++] = &dots;
            break;
        }
        line[n++] = &g;
        length += g.advance;
    }
    for (int i = 0; i < n; ++i) {
        const Glyph &g = *line[i];
        for (int row = 0; row < g.height; ++row) {
            const int dy = y + 35 + g.top + row;
            if (dy < 0 || dy >= height) continue;
            for (int col = 0; col < g.width; ++col) {
                const int dx = x + g.left + col;
                if (dx < 0 || dx >= width || dx >= right) continue;
                const int j = row * g.width + col;
                int a = (coverage[g.offset + j/2] >> ((j & 1) ? 0 : 4)) & 15;
                if (!a) continue;
                auto &dst = pixels[dy * width + dx];
                uint16_t bg = big_endian ? __builtin_bswap16(dst) : dst;
                uint16_t blend = ((((bg & 0xf800) * (15-a) + (ink & 0xf800)*a) / 15) & 0xf800)
                               | (((bg & 31) * (15-a) + (ink & 31)*a) / 15)
                               | ((((bg & 0x07e0) * (15-a) + (ink & 0x07e0)*a) / 15) & 0x07e0);
                dst = big_endian ? __builtin_bswap16(blend) : blend;
            }
        }
        x += g.advance;
    }
}
