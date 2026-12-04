#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

// Replaces a clip wholesale (matched by id) with an edited copy. Used for
// trimming, where start/length/offset (and MIDI note offsets) all change
// together. Undo restores the entire previous clip.
class SetClipCommand : public Command {
public:
    SetClipCommand(TrackId trackId, Clip clip, std::string label = "Trim clip")
        : trackId_(trackId), clip_(std::move(clip)), label_(std::move(label)) {}

    void apply(Project& project) override {
        const Clip* existing = project.findClip(trackId_, clip_.id);
        if (!existing) return;
        if (!captured_) {
            oldClip_ = *existing;
            captured_ = true;
        }
        project.updateClip(trackId_, clip_);
    }

    void revert(Project& project) override { project.updateClip(trackId_, oldClip_); }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    Clip clip_;
    std::string label_;

    bool captured_ = false;
    Clip oldClip_;
};

} // namespace mxr
