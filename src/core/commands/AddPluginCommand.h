#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class AddPluginCommand : public Command {
public:
    AddPluginCommand(TrackId trackId, PluginSlot slot, std::string label = "Add plugin")
        : trackId_(trackId), slot_(std::move(slot)), label_(std::move(label)) {}

    void apply(Project& project) override {
        project.ensurePluginEnabledParam(slot_);
        project.addPlugin(trackId_, slot_);
    }

    void revert(Project& project) override { project.removePlugin(trackId_, slot_.id); }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    PluginSlot slot_;
    std::string label_;
};

} // namespace mxr
