#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <esp_heap_caps.h>

#ifdef __cplusplus
extern "C" {
#endif

// LVGL 9.5 TLSF pool allocator — strictly requires PSRAM (256 KB cannot fit in free internal SRAM)
static inline void *videoplayer_lvgl_pool_alloc(size_t size) {
    void *memory = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) {
        printf("[LVGL] ❌ FATAL: Failed to allocate %u bytes for LVGL TLSF pool from PSRAM!\n",
               (unsigned int)size);
        abort();
    }
    return memory;
}

#ifdef __cplusplus
}
#endif
