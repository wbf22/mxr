#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

// Replaces an automation clip wholesale (matched by id) with an edited copy.
// Used for resizing the strip and for adding/removing/moving points; undo
// restores the entire previous curve.
class SetAutomationClipCommand : public Command {
public:
    SetAutomationClipCommand(TrackId trackId, AutomationClip clip,
                             std::string label = "Edit automation")
        : trackId_(trackId), clip_(std::move(clip)), label_(std::move(label)) {}

    void apply(Project& project) override {
        const AutomationClip* existing = project.findAutomationClip(trackId_, clip_.id);
        if (!existing) return;
        if (!captured_) {
            oldClip_ = *existing;
            captured_ = true;
        }
        project.updateAutomationClip(trackId_, clip_);
    }

    void revert(Project& project) override { project.updateAutomationClip(trackId_, oldClip_); }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    AutomationClip clip_;
    std::string label_;

    bool captured_ = false;
    AutomationClip oldClip_;
};

} // namespace mxr
