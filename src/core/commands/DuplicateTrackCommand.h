#pragma once

#include <cstddef>
#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

// Inserts a pre-built copy of a track (fresh ids supplied by the caller) at the
// given index. Reverting removes it again, so redo re-inserts the same ids.
class DuplicateTrackCommand : public Command {
public:
    DuplicateTrackCommand(Track track, std::size_t index, float volume,
                          std::string label = "Duplicate track")
        : track_(std::move(track)), index_(index), volume_(volume), label_(std::move(label)) {}

    void apply(Project& project) override { project.insertTrackAt(track_, index_, volume_); }

    void revert(Project& project) override { project.removeTrack(track_.id); }

    std::string name() const override { return label_; }

    TrackId trackId() const { return track_.id; }

private:
    Track track_;
    std::size_t index_;
    float volume_;
    std::string label_;
};

} // namespace mxr
