#pragma once

#include <cstddef>

// Hardware-free arbitration between a browser video upload and playback.
//
// Playback holds the SD mutex for a whole file, so an upload can only proceed
// when playback is not running. While an upload session is open ("hold"),
// playback may not start or advance; playback that was interrupted by the
// upload is remembered and offered for resumption once the hold ends.
//
// Not thread-safe by itself: app.cpp guards every call with one critical
// section, which makes "check hold + mark playback running" atomic against
// "set hold + read playback running".
class UploadPlaybackGate {
public:
    static constexpr std::size_t kNameCapacity = 192;

    // Upload side. Returns true when playback is running and must be asked
    // to stop (the caller sends the stop command and waits for the SD lock).
    bool begin_hold();
    void end_hold();
    bool hold_active() const { return hold_; }

    // Playback side. try_begin_playback() refuses while an upload holds.
    bool try_begin_playback();
    void end_playback();
    bool playback_running() const { return running_; }

    // Called after each played item. Returns true when the playback loop must
    // stop for an upload; remembers `current` (the first time) for resume.
    bool interrupt_for_upload(const char *current);

    // Returns the interrupted item once no upload holds any more; one-shot.
    bool take_resume(char *out, std::size_t capacity);
    bool resume_pending() const { return resume_pending_; }
    void clear_resume();

private:
    bool hold_ = false;
    bool running_ = false;
    bool resume_pending_ = false;
    char resume_name_[kNameCapacity] = {};
};
