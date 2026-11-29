#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class MovePluginCommand : public Command {
public:
    MovePluginCommand(TrackId trackId, std::uint64_t slotId, std::size_t newIndex,
                      std::string label = "Reorder plugin")
        : trackId_(trackId), slotId_(slotId), newIndex_(newIndex), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (const Track* track = project.findTrack(trackId_)) {
            for (std::size_t i = 0; i < track->inserts.size(); ++i) {
                if (track->inserts[i].id == slotId_) {
                    oldIndex_ = i;
                    break;
                }
            }
        }
        project.movePlugin(trackId_, slotId_, newIndex_);
    }

    void revert(Project& project) override { project.movePlugin(trackId_, slotId_, oldIndex_); }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    std::uint64_t slotId_;
    std::size_t newIndex_;
    std::size_t oldIndex_ = 0;
    std::string label_;
};

} // namespace mxr
