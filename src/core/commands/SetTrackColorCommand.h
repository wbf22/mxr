#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class SetTrackColorCommand : public Command {
public:
    SetTrackColorCommand(TrackId id, int color, std::string label = "Change track color")
        : id_(id), color_(color), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (!captured_) {
            if (const Track* track = project.findTrack(id_)) oldColor_ = track->color;
            captured_ = true;
        }
        project.setTrackColor(id_, color_);
    }

    void revert(Project& project) override { project.setTrackColor(id_, oldColor_); }

    std::string name() const override { return label_; }

private:
    TrackId id_;
    int color_;
    std::string label_;

    bool captured_ = false;
    int oldColor_ = 0;
};

} // namespace mxr
