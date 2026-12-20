#include "cinema_preview.h"
#include "cinema_title.h"
#include "config.h"
#include "mjpeg_reader.h"
#include "sd_mutex.h"
#include "ui_theme.h"
#include <Arduino.h>
#include <ESP32_JPEG_Library.h>
#include <SD.h>
#include <esp_heap_caps.h>
#include <cstring>

namespace cinema {
namespace {
constexpr int kSide = 80;
constexpr int kWidth = SCREEN_WIDTH;
constexpr int kHeight = SCREEN_HEIGHT;
struct alignas(16) Workspace {
    uint16_t canvas[kWidth * kHeight];
    uint16_t image[kWidth * kHeight];
    uint8_t jpeg[MJPEG_MAX_FRAME_SIZE];
    uint8_t chunk[MJPEG_READ_CHUNK_SIZE];
    uint16_t thumbs[kVisible][kSide * kSide];
};
Workspace *ws = nullptr;
int cached[kVisible] = {-1,-1,-1,-1,-1};
int hero = -1;
uint16_t title_color = 0;
int image_width, image_height;

size_t read_first(File &file, bool still) {
    if (still) {
        const size_t n = file.size();
        if (n > sizeof(ws->jpeg) || n < 4) return 0;
        return file.read(ws->jpeg, n) == n ? n : 0;
    }
    // Never walk a whole AVI looking for a missing SOI/EOI pair.
    MjpegScanner scanner(ws->jpeg, sizeof(ws->jpeg));
    const uint32_t started = millis();
    for (size_t i = 0; i < MJPEG_MAX_FRAME_SIZE + 65536U && millis()-started < 350;
         i += sizeof(ws->chunk)) {
        const size_t n = file.read(ws->chunk, sizeof(ws->chunk));
        if (!n || n > sizeof(ws->chunk)) break;
        size_t consumed = 0;
        auto result = scanner.pushChunk(ws->chunk, n, consumed);
        if (result == MjpegScanResult::FRAME_READY) return scanner.frameSize();
        if (result != MjpegScanResult::NEED_MORE) break;
    }
    return 0;
}

bool decode(const FileCatalog &catalog, int index) {
    if (!sd_mutex_lock(40)) return false;
    File file = SD.open(catalog.at(index).c_str(), FILE_READ);
    size_t n = file ? read_first(file, catalog.typeAt(index) == MediaType::IMAGE) : 0;
    file.close();
    sd_mutex_unlock();
    if (!n) return false;

    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_RAW_TYPE_RGB565_LE;
    auto *decoder = jpeg_dec_open(&cfg);
    if (!decoder) return false;
    jpeg_dec_io_t io{};
    jpeg_dec_header_info_t header{};
    io.inbuf = ws->jpeg;
    io.inbuf_len = n;
    bool ok = jpeg_dec_parse_header(decoder, &io, &header) == JPEG_ERR_OK &&
              header.width > 0 && header.width <= kWidth &&
              header.height > 0 && header.height <= kHeight &&
              io.inbuf_remain > 0 && size_t(io.inbuf_remain) <= n;
    if (ok) {
        io.inbuf = ws->jpeg + (n - io.inbuf_remain);
        io.inbuf_len = io.inbuf_remain;
        io.outbuf = reinterpret_cast<uint8_t *>(ws->image);
        ok = jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
    }
    jpeg_dec_close(decoder);
    image_width = header.width;
    image_height = header.height;
    return ok;
}

uint16_t dim(uint16_t color, int light) {
    // At 8-bit precision R and B cannot share a multiply in a 16-bit layout.
    return ((((color & 0xf800U)*light) >> 8) & 0xf800U) |
           ((((color & 0x07e0U)*light) >> 8) & 0x07e0U) |
           (((color & 0x001fU)*light) >> 8);
}

// Center crop at the target aspect ratio, precompute the horizontal map.
void crop(uint16_t *dst, int width, int height, bool available) {
    const int w = available ? image_width : 1, h = available ? image_height : 1;
    const int cw = w * height > h * width ? h*width/height : w;
    const int ch = w * height > h * width ? h : w*height/width;
    uint16_t xs[kWidth];
    for (int x=0; x<width; ++x) xs[x] = (w-cw)/2 + x*cw/width;
    for (int y=0; y<height; ++y) {
        const auto *src = ws->image + ((h-ch)/2 + y*ch/height)*w;
        int light = 256;
        if (height == kStripTop) {
            if (y < 116) light = 76 + y*180/116;
            if (y >= 168) light = (height-y)*256/(height-168);
        }
        for (int x=0; x<width; ++x)
            *dst++ = dim(available ? src[xs[x]] : 0x21a6, light);
    }
}

void tile(int pos, const uint16_t *thumb) {
    for (int y=0; y<kSide; ++y) {
        const int dy = y<10 ? 10-y : (y>69 ? y-69 : 0);
        int inset = 0;
        while ((10-inset)*(10-inset) + dy*dy > 100) ++inset;
        auto *dst = ws->canvas + (368+y)*kWidth + 20+pos*kPitch;
        std::memcpy(dst+inset, thumb+y*kSide+inset, (kSide-2*inset)*2);
    }
}
}

void invalidate() {
    hero = -1;
    for (int &index : cached) index = -1;
}

const uint16_t *compose(const FileCatalog &catalog, int first, int selected) {
    const uint32_t started = millis();
    if (!ws) {
        auto *raw = heap_caps_malloc(sizeof(Workspace)+15, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!raw) return nullptr;
        ws = reinterpret_cast<Workspace *>((reinterpret_cast<uintptr_t>(raw)+15U) & ~uintptr_t(15U));
    }
    if (hero != selected || title_color != ui_theme_text_primary_rgb565()) {
        const bool ok = decode(catalog, selected);
        crop(ws->canvas, kWidth, kStripTop, ok);
        const int slot = selected % kVisible;
        crop(ws->thumbs[slot], kSide, kSide, ok);
        cached[slot] = ok ? selected : -1;
        title_color = ui_theme_text_primary_rgb565();
        cinema_title(ws->canvas, kWidth, kStripTop, 24, 271, 346, catalog.at(selected).c_str(), false);
        hero = ok ? selected : -1;
    }
    std::memset(ws->canvas + kWidth*kStripTop, 0, (kHeight-kStripTop)*kWidth*2);
    int ready = 0;
    for (int i=0; i<kVisible && size_t(first+i)<catalog.size(); ++i) {
        const int index = first+i, slot = index % kVisible;
        if (index != selected && cached[slot] != index) {
            const bool ok = decode(catalog, index);
            crop(ws->thumbs[slot], kSide, kSide, ok);
            cached[slot] = ok ? index : -1;
        }
        if (cached[slot] == index) ++ready;
        tile(i, ws->thumbs[slot]);
    }
    Serial.printf("[Cinema] items=%u focus=%d first=%d thumbs=%d cover=%d ms=%lu ram=%u psram=%u\n",
                  unsigned(catalog.size()),selected+1,first+1,ready,hero==selected,
                  static_cast<unsigned long>(millis()-started),
                  unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                  unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    return ws->canvas;
}
}
