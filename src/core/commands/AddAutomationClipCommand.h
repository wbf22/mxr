#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class AddAutomationClipCommand : public Command {
public:
    AddAutomationClipCommand(TrackId trackId, AutomationClip clip,
                             std::string label = "Add automation")
        : trackId_(trackId), clip_(std::move(clip)), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (clip_.id == 0) clip_.id = project.allocId();
        project.addAutomationClip(trackId_, clip_);
    }

    void revert(Project& project) override { project.removeAutomationClip(trackId_, clip_.id); }

    std::string name() const override { return label_; }

    AutomationClipId automationId() const { return clip_.id; }

private:
    TrackId trackId_;
    AutomationClip clip_;
    std::string label_;
};

} // namespace mxr
