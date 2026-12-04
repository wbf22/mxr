#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class SetTrackOutputCommand : public Command {
public:
    SetTrackOutputCommand(TrackId id, TrackId output, std::string label = "Route track")
        : id_(id), output_(output), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (const Track* track = project.findTrack(id_)) previous_ = track->output;
        project.setTrackOutput(id_, output_);
    }

    void revert(Project& project) override { project.setTrackOutput(id_, previous_); }

    std::string name() const override { return label_; }

private:
    TrackId id_;
    TrackId output_;
    std::string label_;
    TrackId previous_ = kMasterTrackId;
};

} // namespace mxr
