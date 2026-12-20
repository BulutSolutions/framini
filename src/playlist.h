#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

enum class PlayMode {
    SEQUENTIAL,
    SHUFFLE,
    LOOP_ONE
};

const char *play_mode_label(PlayMode mode);
PlayMode next_play_mode(PlayMode mode);

class Playlist {
public:
    PlayMode mode() const;
    void setMode(PlayMode mode);
    void setRandomSeed(uint32_t seed);

    // Starts a new pass with the file selected by the user.
    void start(std::size_t selected_index, std::size_t catalog_size);

    // Selects the file to play after a natural EOF.
    bool advance(std::size_t catalog_size);

    // Selects the file to play before the current file.
    bool retreat(std::size_t catalog_size);

    // Selects the next file because the user explicitly requested it.
    bool selectNext(std::size_t catalog_size);

    // Selects the previous file because the user explicitly requested it.
    bool selectPrevious(std::size_t catalog_size);

    bool active() const;
    std::size_t currentIndex() const;

private:
    void rebuildShuffle(std::size_t catalog_size, std::size_t avoid_index);

    PlayMode mode_ = PlayMode::SEQUENTIAL;
    std::vector<std::size_t> shuffle_order_;
    std::size_t shuffle_position_ = 0;
    std::size_t current_index_ = 0;
    bool active_ = false;
    std::mt19937 random_{0x4D4A5047U};
};
