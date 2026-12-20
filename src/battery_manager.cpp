#include "battery_manager.h"

#include <Arduino.h>
#include <Wire.h>

#include "XPowersLib.h"
#include "hande_pmu.h"
#include "battery_manager_logic.h"
#include "config.h"
#include "i2c_mutex.h"

namespace {
XPowersPMU power;
bool pmu_ready = false;
int8_t cached_battery_percent = -1;
bool cached_battery_present = false;
bool cached_is_charging = false;
bool cached_external_power = false;
battery_manager_logic::PercentFilter percent_filter;
uint32_t next_battery_poll_ms = 0;
uint32_t last_battery_debug_log_ms = 0;
uint32_t last_i2c_lock_warn_ms = 0;

constexpr uint32_t kBatteryPollIntervalMs = 2000;
constexpr uint32_t kBatteryDebugLogIntervalMs = 10000;
constexpr uint8_t kGaugeMismatchDeltaPct = 35;

int abs_i(int value) {
    return value < 0 ? -value : value;
}

void poll_battery_percent(bool force_poll) {
    if (!pmu_ready) return;

    const uint32_t now_ms = millis();
    if (!force_poll &&
        static_cast<int32_t>(now_ms - next_battery_poll_ms) < 0) {
        return;
    }
    next_battery_poll_ms = now_ms + kBatteryPollIntervalMs;

    if (!i2c_mutex_lock(50)) {
        if (now_ms - last_i2c_lock_warn_ms >= 2000) {
            Serial.println("[BAT] WARN: PMU read skipped (I2C lock timeout)");
            last_i2c_lock_warn_ms = now_ms;
        }
        return;
    }

    const bool prev_present = cached_battery_present;
    const bool prev_charging = cached_is_charging;
    const bool prev_external = cached_external_power;

    const bool battery_connected = power.isBatteryConnect();
    const bool charging = power.isCharging();
    const bool vbus_in = power.isVbusIn();
    const uint16_t batt_mv = power.getBattVoltage();
    const uint16_t vbus_mv = power.getVbusVoltage();
    const int raw_percent =
        battery_connected ? power.getBatteryPercent() : -1;
    i2c_mutex_unlock();

    cached_is_charging = charging;
    cached_external_power = vbus_in || charging || vbus_mv >= 4200;

    bool battery_present = battery_connected;
    if (!battery_present &&
        batt_mv >= battery_manager_logic::kBatteryEmptyMv) {
        battery_present = true;
    }
    if (battery_present && batt_mv < 2500 && cached_external_power &&
        !charging) {
        battery_present = false;
    }
    cached_battery_present = battery_present;

    int8_t candidate_percent = -1;
    int8_t estimated_percent = -1;
    if (battery_present && raw_percent >= 0 && raw_percent <= 100) {
        candidate_percent = static_cast<int8_t>(raw_percent);
    }

    if (battery_present) {
        estimated_percent =
            battery_manager_logic::estimate_percent_from_voltage(batt_mv, cached_external_power, charging);
        const bool raw_invalid = raw_percent < 0 || raw_percent > 100;
        const bool raw_stuck_zero =
            raw_percent == 0 && estimated_percent >= 5;
        const bool raw_implausible_vs_voltage =
            !raw_invalid &&
            abs_i(raw_percent - estimated_percent) >=
                kGaugeMismatchDeltaPct;
        if (raw_invalid || raw_stuck_zero ||
            raw_implausible_vs_voltage) {
            candidate_percent = estimated_percent;
        }
    }

    if (!battery_present) percent_filter.reset();

    const int8_t new_percent =
        battery_present && candidate_percent >= 0
            ? percent_filter.stabilize(
                  candidate_percent, charging, cached_battery_percent,
                  force_poll)
            : -1;

    const bool state_changed =
        prev_present != cached_battery_present ||
        prev_charging != cached_is_charging ||
        prev_external != cached_external_power;

    if (new_percent != cached_battery_percent) {
        cached_battery_percent = new_percent;
        if (cached_battery_percent >= 0) {
            Serial.printf(
                "[BAT] Battery level: %d%% (raw=%d est=%d vbatt=%umV "
                "vbus=%umV present=%d charging=%d ext=%d)\n",
                static_cast<int>(cached_battery_percent), raw_percent,
                static_cast<int>(estimated_percent),
                static_cast<unsigned>(batt_mv),
                static_cast<unsigned>(vbus_mv),
                static_cast<int>(cached_battery_present),
                static_cast<int>(cached_is_charging),
                static_cast<int>(cached_external_power));
        } else {
            Serial.println("[BAT] Battery level unavailable");
        }
    }

    if (force_poll || state_changed ||
        now_ms - last_battery_debug_log_ms >=
            kBatteryDebugLogIntervalMs) {
        const bool using_estimate =
            new_percent >= 0 && estimated_percent >= 0 &&
            new_percent == estimated_percent;
        Serial.printf(
            "[BAT] Telemetry: pct=%d raw=%d est=%d vbatt=%umV "
            "vbus=%umV present=%d charging=%d ext=%d src=%s\n",
            static_cast<int>(new_percent), raw_percent,
            static_cast<int>(estimated_percent),
            static_cast<unsigned>(batt_mv),
            static_cast<unsigned>(vbus_mv),
            static_cast<int>(cached_battery_present),
            static_cast<int>(cached_is_charging),
            static_cast<int>(cached_external_power),
            using_estimate ? "voltage" : "gauge");
        last_battery_debug_log_ms = now_ms;
    }
}
}  // namespace

void battery_manager_init(void) {
    pmu_ready = false;
    cached_battery_percent = -1;
    cached_battery_present = false;
    cached_is_charging = false;
    cached_external_power = false;
    percent_filter.reset();
    next_battery_poll_ms = 0;
    last_battery_debug_log_ms = 0;
    last_i2c_lock_warn_ms = 0;

    if (!i2c_mutex_lock(50)) {
        Serial.println("[BAT] WARN: AXP2101 init skipped (I2C lock timeout)");
        return;
    }
    pmu_ready =
        power.begin(Wire, AXP2101_SLAVE_ADDRESS, TOUCH_SDA, TOUCH_SCL);
    if (pmu_ready) {
        hande_pmu_apply_common(power);
    }
    i2c_mutex_unlock();

    if (!pmu_ready) {
        Serial.println("[BAT] AXP2101 not found");
        return;
    }

    Serial.println("[BAT] AXP2101 initialized");
    poll_battery_percent(true);
}

void battery_manager_update(void) {
    poll_battery_percent(false);
}

int8_t battery_manager_get_percent(void) {
    return cached_battery_percent;
}

bool battery_manager_is_present(void) {
    return pmu_ready && cached_battery_present;
}

bool battery_manager_is_charging(void) {
    return pmu_ready && cached_is_charging;
}

bool battery_manager_is_external_power(void) {
    return pmu_ready && cached_external_power;
}

bool battery_manager_is_ready(void) {
    return pmu_ready;
}
