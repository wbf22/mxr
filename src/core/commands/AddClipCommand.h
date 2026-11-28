#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class AddClipCommand : public Command {
public:
    AddClipCommand(TrackId trackId, Clip clip, std::string label = "Add clip")
        : trackId_(trackId), clip_(std::move(clip)), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (clipId_ == 0) clipId_ = project.allocId();
        Clip clip = clip_;
        clip.id = clipId_;
        project.addClip(trackId_, clip);
    }

    void revert(Project& project) override {
        project.removeClip(trackId_, clipId_);
    }

    std::string name() const override { return label_; }

    ClipId clipId() const { return clipId_; }

private:
    TrackId trackId_;
    Clip clip_;
    ClipId clipId_ = 0;
    std::string label_;
};

} // namespace mxr
