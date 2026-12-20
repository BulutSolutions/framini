#include "battery_manager_logic.h"

#include <stddef.h>

namespace battery_manager_logic {
namespace {
constexpr uint8_t kPercentDeadband = 1;
constexpr uint8_t kChargingStepLimit = 2;
constexpr uint8_t kDischargingStepLimit = 1;

int abs_i(int value) {
    return value < 0 ? -value : value;
}
}  // namespace

int8_t estimate_percent_from_voltage(uint16_t voltage_mv, bool is_external, bool is_charging) {
    if (is_external && !is_charging && voltage_mv >= 4120) return 100;
    if (voltage_mv >= kBatteryFullMv || voltage_mv >= 4180) return 100;
    if (voltage_mv <= kBatteryEmptyMv) return 0;

    if (voltage_mv >= 4120) return static_cast<int8_t>(92 + (voltage_mv - 4120) * 8 / 60);
    if (voltage_mv >= 4000) return static_cast<int8_t>(75 + (voltage_mv - 4000) * 17 / 120);
    if (voltage_mv >= 3900) return static_cast<int8_t>(55 + (voltage_mv - 3900) * 20 / 100);
    if (voltage_mv >= 3800) return static_cast<int8_t>(35 + (voltage_mv - 3800) * 20 / 100);
    if (voltage_mv >= 3700) return static_cast<int8_t>(20 + (voltage_mv - 3700) * 15 / 100);
    if (voltage_mv >= 3600) return static_cast<int8_t>(10 + (voltage_mv - 3600) * 10 / 100);
    if (voltage_mv >= 3400) return static_cast<int8_t>(2 + (voltage_mv - 3400) * 8 / 200);
    return static_cast<int8_t>((voltage_mv - kBatteryEmptyMv) * 2 / 200);
}

void PercentFilter::reset() {
    for (int8_t &sample : samples_) sample = -1;
    sample_count_ = 0;
    sample_next_ = 0;
}

void PercentFilter::push(int8_t percent) {
    if (percent < 0 || percent > 100) return;
    samples_[sample_next_] = percent;
    sample_next_ =
        static_cast<uint8_t>((sample_next_ + 1U) %
                             (sizeof(samples_) / sizeof(samples_[0])));
    if (sample_count_ < sizeof(samples_) / sizeof(samples_[0])) {
        ++sample_count_;
    }
}

int8_t PercentFilter::median() const {
    if (sample_count_ == 0) return -1;

    int8_t sorted[sizeof(samples_) / sizeof(samples_[0])] = {};
    uint8_t count = 0;
    for (int8_t sample : samples_) {
        if (sample >= 0 && sample <= 100) sorted[count++] = sample;
    }
    if (count == 0) return -1;
    for (uint8_t i = 0; i < count; ++i) {
        for (uint8_t j = static_cast<uint8_t>(i + 1); j < count; ++j) {
            if (sorted[j] < sorted[i]) {
                const int8_t value = sorted[i];
                sorted[i] = sorted[j];
                sorted[j] = value;
            }
        }
    }
    return sorted[count / 2];
}

int8_t PercentFilter::stabilize(int8_t candidate_percent, bool charging,
                                int8_t displayed_percent, bool force_poll) {
    if (candidate_percent < 0 || candidate_percent > 100) return -1;

    push(candidate_percent);
    int8_t smoothed_percent = median();
    if (smoothed_percent < 0) smoothed_percent = candidate_percent;

    if (displayed_percent < 0 || force_poll) return smoothed_percent;

    const int max_step =
        charging ? kChargingStepLimit : kDischargingStepLimit;
    const int delta =
        static_cast<int>(smoothed_percent) - static_cast<int>(displayed_percent);
    if (abs_i(delta) <= kPercentDeadband) return displayed_percent;
    if (delta > max_step) {
        return static_cast<int8_t>(displayed_percent + max_step);
    }
    if (delta < -max_step) {
        return static_cast<int8_t>(displayed_percent - max_step);
    }
    return smoothed_percent;
}

}  // namespace battery_manager_logic
