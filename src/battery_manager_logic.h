#pragma once

#include <stdint.h>

namespace battery_manager_logic {

constexpr uint16_t kBatteryEmptyMv = 3200;
constexpr uint16_t kBatteryFullMv = 4200;

int8_t estimate_percent_from_voltage(uint16_t voltage_mv, bool is_external = false, bool is_charging = false);

class PercentFilter {
public:
    void reset();
    int8_t stabilize(int8_t candidate_percent, bool charging,
                     int8_t displayed_percent, bool force_poll);

private:
    void push(int8_t percent);
    int8_t median() const;

    int8_t samples_[5] = {-1, -1, -1, -1, -1};
    uint8_t sample_count_ = 0;
    uint8_t sample_next_ = 0;
};

}  // namespace battery_manager_logic
