#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class RemoveClipCommand : public Command {
public:
    RemoveClipCommand(TrackId trackId, ClipId clipId, std::string label = "Remove clip")
        : trackId_(trackId), clipId_(clipId), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (const Clip* clip = project.findClip(trackId_, clipId_)) {
            removed_ = *clip;
            captured_ = true;
        }
        project.removeClip(trackId_, clipId_);
    }

    void revert(Project& project) override {
        if (captured_) {
            project.addClip(trackId_, removed_);
        }
    }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    ClipId clipId_;
    Clip removed_;
    bool captured_ = false;
    std::string label_;
};

} // namespace mxr
