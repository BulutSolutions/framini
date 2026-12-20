#include "playlist.h"

#include <algorithm>

const char *play_mode_label(PlayMode mode) {
    switch (mode) {
        case PlayMode::SEQUENTIAL: return "SEQ";
        case PlayMode::SHUFFLE: return "SHUF";
        case PlayMode::LOOP_ONE: return "LOOP";
    }
    return "SEQ";
}

PlayMode next_play_mode(PlayMode mode) {
    switch (mode) {
        case PlayMode::SEQUENTIAL: return PlayMode::SHUFFLE;
        case PlayMode::SHUFFLE: return PlayMode::LOOP_ONE;
        case PlayMode::LOOP_ONE: return PlayMode::SEQUENTIAL;
    }
    return PlayMode::SEQUENTIAL;
}

PlayMode Playlist::mode() const { return mode_; }

void Playlist::setMode(PlayMode mode) {
    mode_ = mode;
    shuffle_order_.clear();
    shuffle_position_ = 0;
    active_ = false;
}

void Playlist::setRandomSeed(uint32_t seed) { random_.seed(seed); }

void Playlist::rebuildShuffle(std::size_t catalog_size, std::size_t avoid_index) {
    shuffle_order_.resize(catalog_size);
    for (std::size_t index = 0; index < catalog_size; ++index) {
        shuffle_order_[index] = index;
    }
    std::shuffle(shuffle_order_.begin(), shuffle_order_.end(), random_);

    // A new pass must not repeat the file that ended the previous pass when
    // there is another file available. A one-file catalog necessarily repeats.
    if (catalog_size > 1 && shuffle_order_.front() == avoid_index) {
        std::swap(shuffle_order_.front(), shuffle_order_[1]);
    }
}

void Playlist::start(std::size_t selected_index, std::size_t catalog_size) {
    if (catalog_size == 0 || selected_index >= catalog_size) {
        active_ = false;
        shuffle_order_.clear();
        return;
    }

    current_index_ = selected_index;
    shuffle_position_ = 0;
    active_ = true;

    if (mode_ == PlayMode::SHUFFLE) {
        rebuildShuffle(catalog_size, catalog_size);
        const auto selected = std::find(shuffle_order_.begin(), shuffle_order_.end(),
                                        selected_index);
        std::iter_swap(shuffle_order_.begin(), selected);
        current_index_ = shuffle_order_.front();
    } else {
        shuffle_order_.clear();
    }
}

bool Playlist::advance(std::size_t catalog_size) {
    if (!active_ || catalog_size == 0) return false;

    if (mode_ == PlayMode::LOOP_ONE) return true;

    if (mode_ == PlayMode::SEQUENTIAL) {
        current_index_ = (current_index_ + 1) % catalog_size;
        return true;
    }

    if (shuffle_order_.size() != catalog_size || shuffle_order_.empty()) {
        rebuildShuffle(catalog_size, current_index_);
        shuffle_position_ = 0;
    } else if (shuffle_position_ + 1 < shuffle_order_.size()) {
        ++shuffle_position_;
    } else {
        rebuildShuffle(catalog_size, current_index_);
        shuffle_position_ = 0;
    }
    current_index_ = shuffle_order_[shuffle_position_];
    return true;
}

bool Playlist::retreat(std::size_t catalog_size) {
    if (!active_ || catalog_size == 0) return false;

    if (mode_ == PlayMode::LOOP_ONE) return true;

    if (mode_ == PlayMode::SEQUENTIAL) {
        current_index_ = (current_index_ + catalog_size - 1) % catalog_size;
        return true;
    }

    if (shuffle_order_.size() != catalog_size || shuffle_order_.empty()) {
        rebuildShuffle(catalog_size, current_index_);
        shuffle_position_ = 0;
    } else if (shuffle_position_ > 0) {
        --shuffle_position_;
    }
    current_index_ = shuffle_order_[shuffle_position_];
    return true;
}

bool Playlist::selectNext(std::size_t catalog_size) {
    if (!active_ || catalog_size == 0) return false;

    if (mode_ == PlayMode::LOOP_ONE) {
        current_index_ = (current_index_ + 1) % catalog_size;
        return true;
    }

    return advance(catalog_size);
}

bool Playlist::selectPrevious(std::size_t catalog_size) {
    if (!active_ || catalog_size == 0) return false;

    if (mode_ == PlayMode::LOOP_ONE) {
        current_index_ = (current_index_ + catalog_size - 1) % catalog_size;
        return true;
    }

    return retreat(catalog_size);
}

bool Playlist::active() const { return active_; }
std::size_t Playlist::currentIndex() const { return current_index_; }
