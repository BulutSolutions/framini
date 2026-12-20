#pragma once

#include <stdint.h>

bool sd_mutex_init(void);
bool sd_mutex_lock(uint32_t timeout_ms);
void sd_mutex_unlock(void);
