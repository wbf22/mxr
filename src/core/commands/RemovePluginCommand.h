#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class RemovePluginCommand : public Command {
public:
    RemovePluginCommand(TrackId trackId, std::uint64_t slotId, std::string label = "Remove plugin")
        : trackId_(trackId), slotId_(slotId), label_(std::move(label)) {}

    void apply(Project& project) override {
        const Track* track = project.findTrack(trackId_);
        if (!track) return;
        for (std::size_t i = 0; i < track->inserts.size(); ++i) {
            if (track->inserts[i].id == slotId_) {
                index_ = i;
                slot_ = track->inserts[i];
                break;
            }
        }
        project.removePlugin(trackId_, slotId_);
        lanes_ = project.removePluginAutomation(trackId_, slot_);
    }

    void revert(Project& project) override {
        project.insertPlugin(trackId_, index_, slot_);
        for (const AutomationClip& lane : lanes_) project.addAutomationClip(trackId_, lane);
    }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    std::uint64_t slotId_;
    std::size_t index_ = 0;
    PluginSlot slot_;
    std::vector<AutomationClip> lanes_;
    std::string label_;
};

} // namespace mxr
