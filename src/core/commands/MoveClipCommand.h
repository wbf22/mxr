#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class MoveClipCommand : public Command {
public:
    MoveClipCommand(ClipId clipId, TrackId targetTrackId, double newStartBeats,
                    std::string label = "Move clip")
        : clipId_(clipId), targetTrackId_(targetTrackId), newStart_(newStartBeats),
          label_(std::move(label)) {}

    void apply(Project& project) override {
        TrackId currentTrack = 0;
        if (const Clip* clip = project.findClipAnywhere(clipId_, &currentTrack)) {
            oldTrackId_ = currentTrack;
            oldStart_ = clip->startBeats;
        }
        project.moveClip(clipId_, targetTrackId_, newStart_);
    }

    void revert(Project& project) override {
        project.moveClip(clipId_, oldTrackId_, oldStart_);
    }

    std::string name() const override { return label_; }

private:
    ClipId clipId_;
    TrackId targetTrackId_;
    double newStart_;
    TrackId oldTrackId_ = 0;
    double oldStart_ = 0.0;
    std::string label_;
};

} // namespace mxr
