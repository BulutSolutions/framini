#include <unity.h>

#include <cstring>

#include "upload_playback_gate.h"

void test_upload_without_playback_only_blocks_new_playback() {
    UploadPlaybackGate gate;
    TEST_ASSERT_FALSE(gate.begin_hold());  // nothing to stop
    TEST_ASSERT_FALSE(gate.try_begin_playback());
    gate.end_hold();
    TEST_ASSERT_TRUE(gate.try_begin_playback());
    char name[UploadPlaybackGate::kNameCapacity];
    gate.end_playback();
    TEST_ASSERT_FALSE(gate.take_resume(name, sizeof(name)));
}

void test_upload_stops_playback_and_resumes_it_afterwards() {
    UploadPlaybackGate gate;
    TEST_ASSERT_TRUE(gate.try_begin_playback());
    TEST_ASSERT_FALSE(gate.interrupt_for_upload("a.avi"));  // no upload yet

    TEST_ASSERT_TRUE(gate.begin_hold());  // playback must be asked to stop
    TEST_ASSERT_TRUE(gate.interrupt_for_upload("b.avi"));
    gate.end_playback();

    char name[UploadPlaybackGate::kNameCapacity];
    // No resume while the upload is still open.
    TEST_ASSERT_FALSE(gate.take_resume(name, sizeof(name)));
    TEST_ASSERT_FALSE(gate.try_begin_playback());

    gate.end_hold();
    TEST_ASSERT_TRUE(gate.take_resume(name, sizeof(name)));
    TEST_ASSERT_EQUAL_STRING("b.avi", name);
    TEST_ASSERT_FALSE(gate.take_resume(name, sizeof(name)));  // one-shot
}

void test_first_interrupted_item_is_kept() {
    UploadPlaybackGate gate;
    TEST_ASSERT_TRUE(gate.try_begin_playback());
    gate.begin_hold();
    TEST_ASSERT_TRUE(gate.interrupt_for_upload("first.avi"));
    TEST_ASSERT_TRUE(gate.interrupt_for_upload("second.avi"));
    gate.end_playback();
    gate.end_hold();
    char name[UploadPlaybackGate::kNameCapacity];
    TEST_ASSERT_TRUE(gate.take_resume(name, sizeof(name)));
    TEST_ASSERT_EQUAL_STRING("first.avi", name);
}

void test_no_resume_while_playback_still_running() {
    UploadPlaybackGate gate;
    TEST_ASSERT_TRUE(gate.try_begin_playback());
    gate.begin_hold();
    gate.interrupt_for_upload("clip.avi");
    gate.end_hold();  // upload ended before the loop left playback
    char name[UploadPlaybackGate::kNameCapacity];
    TEST_ASSERT_FALSE(gate.take_resume(name, sizeof(name)));
    gate.end_playback();
    TEST_ASSERT_TRUE(gate.take_resume(name, sizeof(name)));
}

void test_new_playback_supersedes_pending_resume() {
    UploadPlaybackGate gate;
    TEST_ASSERT_TRUE(gate.try_begin_playback());
    gate.begin_hold();
    gate.interrupt_for_upload("old.avi");
    gate.end_playback();
    gate.end_hold();
    TEST_ASSERT_TRUE(gate.try_begin_playback());  // user picked something
    gate.end_playback();
    char name[UploadPlaybackGate::kNameCapacity];
    TEST_ASSERT_FALSE(gate.take_resume(name, sizeof(name)));
}

void test_too_small_output_or_empty_name_is_rejected() {
    UploadPlaybackGate gate;
    gate.try_begin_playback();
    gate.begin_hold();
    gate.interrupt_for_upload("");
    TEST_ASSERT_FALSE(gate.resume_pending());
    gate.interrupt_for_upload("clip.avi");
    gate.end_playback();
    gate.end_hold();
    char tiny[4];
    TEST_ASSERT_FALSE(gate.take_resume(tiny, sizeof(tiny)));
    TEST_ASSERT_TRUE(gate.resume_pending());
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_upload_without_playback_only_blocks_new_playback);
    RUN_TEST(test_upload_stops_playback_and_resumes_it_afterwards);
    RUN_TEST(test_first_interrupted_item_is_kept);
    RUN_TEST(test_no_resume_while_playback_still_running);
    RUN_TEST(test_new_playback_supersedes_pending_resume);
    RUN_TEST(test_too_small_output_or_empty_name_is_rejected);
    return UNITY_END();
}
