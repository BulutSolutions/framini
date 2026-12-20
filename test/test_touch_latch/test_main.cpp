#include <unity.h>

#include "touch_latch.h"

void test_eof_resync_allows_first_new_press() {
    bool was_active = true;
    touch_latch_sync(was_active, false);

    TEST_ASSERT_TRUE(touch_latch_update(was_active, true));
}

void test_held_stop_press_is_ignored_until_release_and_new_press() {
    bool was_active = false;
    touch_latch_sync(was_active, true);

    TEST_ASSERT_FALSE(touch_latch_update(was_active, true));
    TEST_ASSERT_FALSE(touch_latch_update(was_active, false));
    TEST_ASSERT_TRUE(touch_latch_update(was_active, true));
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_eof_resync_allows_first_new_press);
    RUN_TEST(test_held_stop_press_is_ignored_until_release_and_new_press);
    return UNITY_END();
}
