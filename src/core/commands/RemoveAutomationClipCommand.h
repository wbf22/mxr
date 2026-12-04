#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class RemoveAutomationClipCommand : public Command {
public:
    RemoveAutomationClipCommand(TrackId trackId, AutomationClipId clipId,
                                std::string label = "Remove automation")
        : trackId_(trackId), clipId_(clipId), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (const AutomationClip* clip = project.findAutomationClip(trackId_, clipId_)) {
            removed_ = *clip;
            captured_ = true;
        }
        project.removeAutomationClip(trackId_, clipId_);
    }

    void revert(Project& project) override {
        if (captured_) project.addAutomationClip(trackId_, removed_);
    }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    AutomationClipId clipId_;
    AutomationClip removed_;
    bool captured_ = false;
    std::string label_;
};

} // namespace mxr
