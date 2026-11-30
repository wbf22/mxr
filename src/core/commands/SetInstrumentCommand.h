#pragma once

#include <optional>
#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

// Adds, replaces or clears a track's instrument. A null slot clears it.
class SetInstrumentCommand : public Command {
public:
    SetInstrumentCommand(TrackId trackId, std::optional<PluginSlot> slot,
                         std::string label = "Set instrument")
        : trackId_(trackId), slot_(std::move(slot)), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (const PluginSlot* current = project.findInstrument(trackId_)) {
            old_ = *current;
        } else {
            old_.reset();
        }
        if (slot_) {
            project.setInstrument(trackId_, *slot_);
        } else {
            project.removeInstrument(trackId_);
        }
    }

    void revert(Project& project) override {
        if (old_) {
            project.setInstrument(trackId_, *old_);
        } else {
            project.removeInstrument(trackId_);
        }
    }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    std::optional<PluginSlot> slot_;
    std::optional<PluginSlot> old_;
    std::string label_;
};

} // namespace mxr
