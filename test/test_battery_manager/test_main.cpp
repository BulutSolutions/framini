#include <unity.h>

#include "battery_manager_logic.h"

using battery_manager_logic::PercentFilter;
using battery_manager_logic::estimate_percent_from_voltage;

void test_voltage_curve_boundaries() {
    TEST_ASSERT_EQUAL_INT8(0, estimate_percent_from_voltage(3000));
    TEST_ASSERT_EQUAL_INT8(0, estimate_percent_from_voltage(3200));
    TEST_ASSERT_EQUAL_INT8(1, estimate_percent_from_voltage(3399));
    TEST_ASSERT_EQUAL_INT8(2, estimate_percent_from_voltage(3400));
    TEST_ASSERT_EQUAL_INT8(9, estimate_percent_from_voltage(3599));
    TEST_ASSERT_EQUAL_INT8(10, estimate_percent_from_voltage(3600));
    TEST_ASSERT_EQUAL_INT8(19, estimate_percent_from_voltage(3699));
    TEST_ASSERT_EQUAL_INT8(20, estimate_percent_from_voltage(3700));
    TEST_ASSERT_EQUAL_INT8(34, estimate_percent_from_voltage(3799));
    TEST_ASSERT_EQUAL_INT8(35, estimate_percent_from_voltage(3800));
    TEST_ASSERT_EQUAL_INT8(54, estimate_percent_from_voltage(3899));
    TEST_ASSERT_EQUAL_INT8(55, estimate_percent_from_voltage(3900));
    TEST_ASSERT_EQUAL_INT8(74, estimate_percent_from_voltage(3999));
    TEST_ASSERT_EQUAL_INT8(75, estimate_percent_from_voltage(4000));
    TEST_ASSERT_EQUAL_INT8(89, estimate_percent_from_voltage(4099));
    TEST_ASSERT_EQUAL_INT8(89, estimate_percent_from_voltage(4100));
    TEST_ASSERT_EQUAL_INT8(99, estimate_percent_from_voltage(4179));
    TEST_ASSERT_EQUAL_INT8(100, estimate_percent_from_voltage(4180));
    TEST_ASSERT_EQUAL_INT8(100, estimate_percent_from_voltage(4200));
    TEST_ASSERT_EQUAL_INT8(100, estimate_percent_from_voltage(4300));
}

void test_five_sample_median_rejects_a_single_spike() {
    PercentFilter filter;
    filter.reset();
    int8_t displayed = filter.stabilize(50, false, -1, true);
    displayed = filter.stabilize(50, false, displayed, false);
    displayed = filter.stabilize(90, false, displayed, false);
    displayed = filter.stabilize(50, false, displayed, false);
    displayed = filter.stabilize(50, false, displayed, false);
    TEST_ASSERT_EQUAL_INT8(50, displayed);
}

void test_one_percent_deadband_holds_displayed_value() {
    PercentFilter filter;
    filter.reset();
    const int8_t displayed = filter.stabilize(50, false, -1, true);
    TEST_ASSERT_EQUAL_INT8(
        50, filter.stabilize(51, false, displayed, false));
}

void test_charging_step_is_limited_to_two_percent() {
    PercentFilter filter;
    filter.reset();
    const int8_t displayed = filter.stabilize(50, true, -1, true);
    TEST_ASSERT_EQUAL_INT8(
        52, filter.stabilize(90, true, displayed, false));
}

void test_discharging_step_is_limited_to_one_percent() {
    PercentFilter filter;
    filter.reset();
    int8_t displayed = filter.stabilize(80, false, -1, true);
    displayed = filter.stabilize(20, false, displayed, false);
    TEST_ASSERT_EQUAL_INT8(
        79, filter.stabilize(20, false, displayed, false));
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_voltage_curve_boundaries);
    RUN_TEST(test_five_sample_median_rejects_a_single_spike);
    RUN_TEST(test_one_percent_deadband_holds_displayed_value);
    RUN_TEST(test_charging_step_is_limited_to_two_percent);
    RUN_TEST(test_discharging_step_is_limited_to_one_percent);
    return UNITY_END();
}
