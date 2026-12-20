#include <unity.h>

#include "hande_system_menu_policy.h"
#include "system_transition_guard.h"

#include <type_traits>

using namespace hande_system_menu;
static_assert(std::is_trivially_copyable<ButtonHold>::value, "POD hold policy");
static_assert(std::is_trivially_copyable<SystemTransitionGuard>::value, "POD transition gate");

namespace {
ButtonHold pressed_at(uint32_t started) {
    ButtonHold hold{};
    hold.reset(false, started - 100U);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::NONE),
        static_cast<int>(hold.update(true, started - kDebounceMs)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::STARTED),
        static_cast<int>(hold.update(true, started)));
    return hold;
}

void no_action_when_idle() {
    ButtonHold hold{};
    hold.reset(false, 0);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::NONE),
        static_cast<int>(hold.update(false, 999999U)));
    TEST_ASSERT_FALSE(hold.tracking);
}

void short_gpio_glitch_is_ignored() {
    ButtonHold hold{};
    hold.reset(false, 0);
    hold.update(true, 100);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::NONE),
        static_cast<int>(hold.update(true, 129)));
    hold.update(false, 129);
    hold.update(false, 200);
    TEST_ASSERT_FALSE(hold.tracking);
}

void requires_complete_five_second_hold() {
    ButtonHold hold = pressed_at(1000);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::NONE),
        static_cast<int>(hold.update(true, 5999)));
    TEST_ASSERT_EQUAL_UINT8(99, hold.progress);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::COMPLETED),
        static_cast<int>(hold.update(true, 6000)));
    TEST_ASSERT_EQUAL_UINT8(100, hold.progress);
}

void progress_is_monotonic_and_bounded() {
    ButtonHold hold = pressed_at(1000);
    for (uint32_t percent = 0; percent < 100; ++percent) {
        hold.update(true, 1000U + percent * 50U);
        TEST_ASSERT_EQUAL_UINT8(percent, hold.progress);
    }
    hold.update(true, 6100U);
    TEST_ASSERT_EQUAL_UINT8(100, hold.progress);
}

void early_release_cancels() {
    ButtonHold hold = pressed_at(1000);
    hold.update(false, 2000);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::CANCELLED),
        static_cast<int>(hold.update(false, 2030)));
    TEST_ASSERT_FALSE(hold.tracking);
    TEST_ASSERT_EQUAL_UINT8(0, hold.progress);
}

void release_at_threshold_never_opens_menu() {
    ButtonHold hold = pressed_at(1000);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::NONE),
        static_cast<int>(hold.update(false, 6000)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::CANCELLED),
        static_cast<int>(hold.update(false, 6030)));
}

void brief_release_bounce_does_not_cancel() {
    ButtonHold hold = pressed_at(1000);
    hold.update(false, 2500);
    hold.update(true, 2510);
    TEST_ASSERT_TRUE(hold.tracking);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::COMPLETED),
        static_cast<int>(hold.update(true, 6000)));
}

void long_hold_is_one_shot() {
    ButtonHold hold = pressed_at(1000);
    hold.update(true, 6000);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::NONE),
        static_cast<int>(hold.update(true, UINT32_MAX)));
    TEST_ASSERT_EQUAL_UINT8(100, hold.progress);
}

void boot_held_button_requires_release() {
    ButtonHold hold{};
    hold.reset(true, 0);
    hold.update(true, 20000);
    TEST_ASSERT_FALSE(hold.tracking);
    hold.update(false, 20001);
    hold.update(false, 20031);
    hold.update(true, 21000);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::STARTED),
        static_cast<int>(hold.update(true, 21030)));
}

void fresh_press_after_completion_can_open_again() {
    ButtonHold hold = pressed_at(1000);
    hold.update(true, 6000);
    hold.update(false, 6010);
    hold.update(false, 6040);
    hold.update(true, 6100);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::STARTED),
        static_cast<int>(hold.update(true, 6130)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::COMPLETED),
        static_cast<int>(hold.update(true, 11130)));
}

void hold_survives_millis_rollover() {
    const uint32_t start = UINT32_MAX - 1000U;
    ButtonHold hold = pressed_at(start);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::NONE),
        static_cast<int>(hold.update(true, start + 4999U)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::COMPLETED),
        static_cast<int>(hold.update(true, start + 5000U)));
}

void debounce_survives_millis_rollover() {
    ButtonHold hold{};
    hold.reset(false, UINT32_MAX - 100U);
    hold.update(true, UINT32_MAX - 10U);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(HoldEvent::STARTED),
        static_cast<int>(hold.update(true, 19U)));
}

void timeout_survives_millis_rollover() {
    const uint32_t shown = UINT32_MAX - 100U;
    TEST_ASSERT_FALSE(choice_expired(shown + 14999U, shown));
    TEST_ASSERT_TRUE(choice_expired(shown + 15000U, shown));
}

void hold_page_cannot_trigger_any_action() {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::NONE),
        static_cast<int>(hit_test(Page::HOLD, 300, 310)));
}

void menu_reset_is_only_a_prompt() {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::RESET_PROMPT),
        static_cast<int>(hit_test(Page::CHOICES, 300, 310)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::RESET_CONFIRMED),
        static_cast<int>(hit_test(Page::RESET_CONFIRM, 300, 310)));
}

void menu_actions_are_reachable() {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::RESTART),
        static_cast<int>(hit_test(Page::CHOICES, 130, 208)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::CANCEL),
        static_cast<int>(hit_test(Page::CHOICES, 330, 208)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::RESET_PROMPT),
        static_cast<int>(hit_test(Page::CHOICES, 230, 302)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::CANCEL),
        static_cast<int>(hit_test(Page::RESET_CONFIRM, 130, 330)));
}

void taps_that_miss_every_button_are_outside() {
    // Below the buttons, in a corner and on the title area of both pages.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::OUTSIDE),
        static_cast<int>(hit_test(Page::CHOICES, 240, 400)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::OUTSIDE),
        static_cast<int>(hit_test(Page::CHOICES, 0, 0)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::OUTSIDE),
        static_cast<int>(hit_test(Page::CHOICES, 240, 80)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::OUTSIDE),
        static_cast<int>(hit_test(Page::RESET_CONFIRM, 240, 120)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::OUTSIDE),
        static_cast<int>(hit_test(Page::RESET_CONFIRM, 479, 479)));
    // The CHOICES row layout does not leak into the confirmation page.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::OUTSIDE),
        static_cast<int>(hit_test(Page::RESET_CONFIRM, 130, 208)));
    // The hold ring never reacts to taps, not even to close itself.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(Action::NONE),
        static_cast<int>(hit_test(Page::HOLD, 0, 0)));
}

void extended_targets_do_not_overlap() {
    for (int16_t y = 0; y < 480; ++y) {
        for (int16_t x = 0; x < 480; ++x) {
            const unsigned hits = kRestartButton.contains(x, y) + kCancelButton.contains(x, y) +
                kResetButton.contains(x, y);
            TEST_ASSERT_LESS_OR_EQUAL_UINT(1, hits);
        }
    }
    TEST_ASSERT_TRUE(kRestartButton.contains(32, 160));
    TEST_ASSERT_FALSE(kRestartButton.contains(31, 160));
    TEST_ASSERT_FALSE(kRestartButton.contains(240, 208));
    for (int16_t y = 0; y < 480; ++y) {
        for (int16_t x = 0; x < 480; ++x) {
            TEST_ASSERT_LESS_OR_EQUAL_UINT(1,
                kConfirmCancelButton.contains(x, y) +
                kConfirmResetButton.contains(x, y));
        }
    }
}

void background_transfer_blocks_system_transition() {
    SystemTransitionGuard gate{};
    TEST_ASSERT_FALSE(gate.begin(true));
    TEST_ASSERT_FALSE(gate.transitioning);
}

void in_flight_http_handler_blocks_system_transition() {
    SystemTransitionGuard gate{};
    TEST_ASSERT_TRUE(gate.enter_http());
    TEST_ASSERT_FALSE(gate.begin(false));
    gate.leave_http();
    TEST_ASSERT_TRUE(gate.begin(false));
}

void committed_transition_blocks_new_http() {
    SystemTransitionGuard gate{};
    TEST_ASSERT_TRUE(gate.begin(false));
    TEST_ASSERT_FALSE(gate.enter_http());
    TEST_ASSERT_FALSE(gate.begin(false));
}

void failed_action_releases_gate_for_retry() {
    SystemTransitionGuard gate{};
    TEST_ASSERT_TRUE(gate.begin(false));
    gate.end();
    TEST_ASSERT_TRUE(gate.enter_http());
    gate.leave_http();
    TEST_ASSERT_TRUE(gate.begin(false));
}

} // namespace

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(no_action_when_idle);
    RUN_TEST(short_gpio_glitch_is_ignored);
    RUN_TEST(requires_complete_five_second_hold);
    RUN_TEST(progress_is_monotonic_and_bounded);
    RUN_TEST(early_release_cancels);
    RUN_TEST(release_at_threshold_never_opens_menu);
    RUN_TEST(brief_release_bounce_does_not_cancel);
    RUN_TEST(long_hold_is_one_shot);
    RUN_TEST(boot_held_button_requires_release);
    RUN_TEST(fresh_press_after_completion_can_open_again);
    RUN_TEST(hold_survives_millis_rollover);
    RUN_TEST(debounce_survives_millis_rollover);
    RUN_TEST(timeout_survives_millis_rollover);
    RUN_TEST(hold_page_cannot_trigger_any_action);
    RUN_TEST(menu_reset_is_only_a_prompt);
    RUN_TEST(menu_actions_are_reachable);
    RUN_TEST(taps_that_miss_every_button_are_outside);
    RUN_TEST(extended_targets_do_not_overlap);
    RUN_TEST(background_transfer_blocks_system_transition);
    RUN_TEST(in_flight_http_handler_blocks_system_transition);
    RUN_TEST(committed_transition_blocks_new_http);
    RUN_TEST(failed_action_releases_gate_for_retry);
    return UNITY_END();
}
