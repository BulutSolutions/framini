#include "upload_playback_gate.h"

#include <cstring>

bool UploadPlaybackGate::begin_hold() {
    hold_ = true;
    return running_;
}

void UploadPlaybackGate::end_hold() {
    hold_ = false;
}

bool UploadPlaybackGate::try_begin_playback() {
    if (hold_) return false;
    running_ = true;
    // Starting something new supersedes an older interrupted item.
    clear_resume();
    return true;
}

void UploadPlaybackGate::end_playback() {
    running_ = false;
}

bool UploadPlaybackGate::interrupt_for_upload(const char *current) {
    if (!hold_) return false;
    if (!resume_pending_ && current != nullptr && current[0] != '\0' &&
        std::strlen(current) < sizeof(resume_name_)) {
        std::strcpy(resume_name_, current);
        resume_pending_ = true;
    }
    return true;
}

bool UploadPlaybackGate::take_resume(char *out, std::size_t capacity) {
    if (hold_ || running_ || !resume_pending_ || out == nullptr ||
        capacity <= std::strlen(resume_name_)) {
        return false;
    }
    std::strcpy(out, resume_name_);
    clear_resume();
    return true;
}

void UploadPlaybackGate::clear_resume() {
    resume_pending_ = false;
    resume_name_[0] = '\0';
}
