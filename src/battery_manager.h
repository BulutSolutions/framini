#pragma once

#include <stdint.h>

void battery_manager_init(void);
void battery_manager_update(void);

// Returns 0..100 when available, or -1 when unavailable/unknown.
int8_t battery_manager_get_percent(void);
bool battery_manager_is_present(void);
bool battery_manager_is_charging(void);
bool battery_manager_is_external_power(void);
bool battery_manager_is_ready(void);
