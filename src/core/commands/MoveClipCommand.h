#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class MoveClipCommand : public Command {
public:
    MoveClipCommand(TrackId trackId, ClipId clipId, double newStartBeats,
                    std::string label = "Move clip")
        : trackId_(trackId), clipId_(clipId), newStart_(newStartBeats), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (Clip* clip = project.findClip(trackId_, clipId_)) {
            oldStart_ = clip->startBeats;
            clip->startBeats = newStart_;
        }
        project.markChanged();
    }

    void revert(Project& project) override {
        if (Clip* clip = project.findClip(trackId_, clipId_)) {
            clip->startBeats = oldStart_;
        }
        project.markChanged();
    }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    ClipId clipId_;
    double newStart_;
    double oldStart_ = 0.0;
    std::string label_;
};

} // namespace mxr
