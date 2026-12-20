#include <unity.h>

#include "playlist.h"

#include <set>

void test_mode_cycle_and_labels() {
    TEST_ASSERT_EQUAL_STRING("SEQ", play_mode_label(PlayMode::SEQUENTIAL));
    TEST_ASSERT_EQUAL_STRING("SHUF", play_mode_label(PlayMode::SHUFFLE));
    TEST_ASSERT_EQUAL_STRING("LOOP", play_mode_label(PlayMode::LOOP_ONE));
    TEST_ASSERT_EQUAL(static_cast<int>(PlayMode::SHUFFLE),
                     static_cast<int>(next_play_mode(PlayMode::SEQUENTIAL)));
    TEST_ASSERT_EQUAL(static_cast<int>(PlayMode::LOOP_ONE),
                     static_cast<int>(next_play_mode(PlayMode::SHUFFLE)));
    TEST_ASSERT_EQUAL(static_cast<int>(PlayMode::SEQUENTIAL),
                     static_cast<int>(next_play_mode(PlayMode::LOOP_ONE)));
}

void test_sequential_wraps_at_catalog_end() {
    Playlist playlist;
    playlist.start(2, 3);
    TEST_ASSERT_EQUAL_UINT32(2, playlist.currentIndex());
    TEST_ASSERT_TRUE(playlist.advance(3));
    TEST_ASSERT_EQUAL_UINT32(0, playlist.currentIndex());
    TEST_ASSERT_TRUE(playlist.advance(3));
    TEST_ASSERT_EQUAL_UINT32(1, playlist.currentIndex());
}

void test_sequential_retreat_wraps_at_catalog_start() {
    Playlist playlist;
    playlist.start(0, 3);
    TEST_ASSERT_TRUE(playlist.retreat(3));
    TEST_ASSERT_EQUAL_UINT32(2, playlist.currentIndex());
}

void test_sequential_advance_then_retreat_returns_to_original() {
    Playlist playlist;
    playlist.start(1, 3);
    TEST_ASSERT_TRUE(playlist.advance(3));
    TEST_ASSERT_TRUE(playlist.retreat(3));
    TEST_ASSERT_EQUAL_UINT32(1, playlist.currentIndex());
}

void test_loop_one_repeats_selected_file() {
    Playlist playlist;
    playlist.setMode(PlayMode::LOOP_ONE);
    playlist.start(1, 3);
    for (int count = 0; count < 5; ++count) {
        TEST_ASSERT_TRUE(playlist.advance(3));
        TEST_ASSERT_EQUAL_UINT32(1, playlist.currentIndex());
    }
}

void test_loop_one_retreat_keeps_selected_file() {
    Playlist playlist;
    playlist.setMode(PlayMode::LOOP_ONE);
    playlist.start(1, 3);
    TEST_ASSERT_TRUE(playlist.retreat(3));
    TEST_ASSERT_EQUAL_UINT32(1, playlist.currentIndex());
}

void test_loop_one_select_next_wraps_at_catalog_end() {
    Playlist playlist;
    playlist.setMode(PlayMode::LOOP_ONE);
    playlist.start(2, 3);
    TEST_ASSERT_TRUE(playlist.selectNext(3));
    TEST_ASSERT_EQUAL_UINT32(0, playlist.currentIndex());
}

void test_loop_one_select_previous_wraps_at_catalog_start() {
    Playlist playlist;
    playlist.setMode(PlayMode::LOOP_ONE);
    playlist.start(0, 3);
    TEST_ASSERT_TRUE(playlist.selectPrevious(3));
    TEST_ASSERT_EQUAL_UINT32(2, playlist.currentIndex());
}

void test_loop_one_select_next_then_previous_returns_to_original() {
    Playlist playlist;
    playlist.setMode(PlayMode::LOOP_ONE);
    playlist.start(1, 3);
    TEST_ASSERT_TRUE(playlist.selectNext(3));
    TEST_ASSERT_TRUE(playlist.selectPrevious(3));
    TEST_ASSERT_EQUAL_UINT32(1, playlist.currentIndex());
}

void test_sequential_manual_selection_matches_automatic_movement() {
    Playlist manual;
    Playlist automatic;
    manual.start(2, 3);
    automatic.start(2, 3);

    TEST_ASSERT_EQUAL(automatic.advance(3), manual.selectNext(3));
    TEST_ASSERT_EQUAL_UINT32(automatic.currentIndex(), manual.currentIndex());
    TEST_ASSERT_EQUAL(automatic.retreat(3), manual.selectPrevious(3));
    TEST_ASSERT_EQUAL_UINT32(automatic.currentIndex(), manual.currentIndex());
}

void test_shuffle_manual_selection_matches_automatic_movement() {
    Playlist manual;
    Playlist automatic;
    manual.setMode(PlayMode::SHUFFLE);
    automatic.setMode(PlayMode::SHUFFLE);
    manual.setRandomSeed(1234);
    automatic.setRandomSeed(1234);
    manual.start(2, 4);
    automatic.start(2, 4);

    TEST_ASSERT_EQUAL(automatic.advance(4), manual.selectNext(4));
    TEST_ASSERT_EQUAL_UINT32(automatic.currentIndex(), manual.currentIndex());
    TEST_ASSERT_EQUAL(automatic.retreat(4), manual.selectPrevious(4));
    TEST_ASSERT_EQUAL_UINT32(automatic.currentIndex(), manual.currentIndex());
}

void test_shuffle_visits_every_file_and_avoids_pass_boundary_repeat() {
    Playlist playlist;
    playlist.setMode(PlayMode::SHUFFLE);
    playlist.setRandomSeed(1234);
    playlist.start(2, 4);

    std::set<std::size_t> first_pass = {playlist.currentIndex()};
    for (int count = 0; count < 3; ++count) {
        TEST_ASSERT_TRUE(playlist.advance(4));
        first_pass.insert(playlist.currentIndex());
    }
    TEST_ASSERT_EQUAL_UINT32(4, first_pass.size());

    const std::size_t last_file = playlist.currentIndex();
    TEST_ASSERT_TRUE(playlist.advance(4));
    TEST_ASSERT_NOT_EQUAL(last_file, playlist.currentIndex());

    std::set<std::size_t> second_pass = {playlist.currentIndex()};
    for (int count = 0; count < 3; ++count) {
        TEST_ASSERT_TRUE(playlist.advance(4));
        second_pass.insert(playlist.currentIndex());
    }
    TEST_ASSERT_EQUAL_UINT32(4, second_pass.size());
}

void test_shuffle_advance_then_retreat_returns_to_original_within_pass() {
    Playlist playlist;
    playlist.setMode(PlayMode::SHUFFLE);
    playlist.setRandomSeed(1234);
    playlist.start(2, 4);
    const std::size_t original_index = playlist.currentIndex();
    TEST_ASSERT_TRUE(playlist.advance(4));
    TEST_ASSERT_TRUE(playlist.retreat(4));
    TEST_ASSERT_EQUAL_UINT32(original_index, playlist.currentIndex());
}

void test_shuffle_retreat_at_pass_start_keeps_order() {
    Playlist playlist;
    playlist.setMode(PlayMode::SHUFFLE);
    playlist.setRandomSeed(1234);
    playlist.start(2, 4);
    const std::size_t first_index = playlist.currentIndex();
    TEST_ASSERT_TRUE(playlist.advance(4));
    const std::size_t second_index = playlist.currentIndex();
    TEST_ASSERT_TRUE(playlist.retreat(4));
    TEST_ASSERT_EQUAL_UINT32(first_index, playlist.currentIndex());
    TEST_ASSERT_TRUE(playlist.retreat(4));
    TEST_ASSERT_EQUAL_UINT32(first_index, playlist.currentIndex());
    TEST_ASSERT_TRUE(playlist.advance(4));
    TEST_ASSERT_EQUAL_UINT32(second_index, playlist.currentIndex());
}

void test_retreat_returns_false_for_empty_catalog() {
    Playlist playlist;
    playlist.start(0, 0);
    TEST_ASSERT_FALSE(playlist.retreat(0));
}

void test_manual_selection_returns_false_for_empty_catalog() {
    Playlist playlist;
    playlist.start(0, 0);
    TEST_ASSERT_FALSE(playlist.selectNext(0));
    TEST_ASSERT_FALSE(playlist.selectPrevious(0));
}

void test_invalid_start_is_inactive() {
    Playlist playlist;
    playlist.start(3, 3);
    TEST_ASSERT_FALSE(playlist.active());
    TEST_ASSERT_FALSE(playlist.advance(3));
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_mode_cycle_and_labels);
    RUN_TEST(test_sequential_wraps_at_catalog_end);
    RUN_TEST(test_sequential_retreat_wraps_at_catalog_start);
    RUN_TEST(test_sequential_advance_then_retreat_returns_to_original);
    RUN_TEST(test_loop_one_repeats_selected_file);
    RUN_TEST(test_loop_one_retreat_keeps_selected_file);
    RUN_TEST(test_loop_one_select_next_wraps_at_catalog_end);
    RUN_TEST(test_loop_one_select_previous_wraps_at_catalog_start);
    RUN_TEST(test_loop_one_select_next_then_previous_returns_to_original);
    RUN_TEST(test_sequential_manual_selection_matches_automatic_movement);
    RUN_TEST(test_shuffle_manual_selection_matches_automatic_movement);
    RUN_TEST(test_shuffle_visits_every_file_and_avoids_pass_boundary_repeat);
    RUN_TEST(test_shuffle_advance_then_retreat_returns_to_original_within_pass);
    RUN_TEST(test_shuffle_retreat_at_pass_start_keeps_order);
    RUN_TEST(test_retreat_returns_false_for_empty_catalog);
    RUN_TEST(test_manual_selection_returns_false_for_empty_catalog);
    RUN_TEST(test_invalid_start_is_inactive);
    return UNITY_END();
}
