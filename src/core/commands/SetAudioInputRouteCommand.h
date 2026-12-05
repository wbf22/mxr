#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

// Maps one physical audio input channel to a track (or 0 to clear it). Undoable
// so the routing dialog participates in undo/redo like every other edit.
class SetAudioInputRouteCommand : public Command {
public:
    SetAudioInputRouteCommand(int channel, TrackId track,
                              std::string label = "Route audio input")
        : channel_(channel), track_(track), label_(std::move(label)) {}

    void apply(Project& project) override {
        previous_ = project.audioInputRoute(channel_);
        captured_ = true;
        project.setAudioInputRoute(channel_, track_);
    }

    void revert(Project& project) override {
        if (captured_) project.setAudioInputRoute(channel_, previous_);
    }

    std::string name() const override { return label_; }

private:
    int channel_;
    TrackId track_;
    TrackId previous_ = 0;
    bool captured_ = false;
    std::string label_;
};

} // namespace mxr
