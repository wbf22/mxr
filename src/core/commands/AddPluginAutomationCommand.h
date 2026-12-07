#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

// Adds an automation lane for a plugin parameter, binding the parameter to a
// project Param first. The binding is left in place on revert: it is invisible
// on its own, and keeping it means redo resolves to the same ParamId.
class AddPluginAutomationCommand : public Command {
public:
    AddPluginAutomationCommand(TrackId trackId, std::uint64_t slotId, std::uint32_t pluginParamId,
                               AutomationClip clip, float value,
                               std::string label = "Add automation")
        : trackId_(trackId),
          slotId_(slotId),
          pluginParamId_(pluginParamId),
          clip_(std::move(clip)),
          value_(value),
          label_(std::move(label)) {}

    void apply(Project& project) override {
        const ParamId param =
            project.bindPluginParam(trackId_, slotId_, pluginParamId_, clip_.name, value_);
        if (param == kInvalidParamId) return;
        if (clip_.id == 0) clip_.id = project.allocId();
        clip_.target = AutomationTarget::Param;
        clip_.param = param;
        project.addAutomationClip(trackId_, clip_);
    }

    void revert(Project& project) override { project.removeAutomationClip(trackId_, clip_.id); }

    std::string name() const override { return label_; }

    AutomationClipId automationId() const { return clip_.id; }

private:
    TrackId trackId_;
    std::uint64_t slotId_;
    std::uint32_t pluginParamId_;
    AutomationClip clip_;
    float value_;
    std::string label_;
};

} // namespace mxr
