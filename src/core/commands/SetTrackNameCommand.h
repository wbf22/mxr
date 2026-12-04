#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class SetTrackNameCommand : public Command {
public:
    SetTrackNameCommand(TrackId id, std::string name, std::string label = "Rename track")
        : id_(id), name_(std::move(name)), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (!captured_) {
            if (const Track* track = project.findTrack(id_)) oldName_ = track->name;
            captured_ = true;
        }
        project.setTrackName(id_, name_);
    }

    void revert(Project& project) override { project.setTrackName(id_, oldName_); }

    std::string name() const override { return label_; }

private:
    TrackId id_;
    std::string name_;
    std::string label_;

    bool captured_ = false;
    std::string oldName_;
};

} // namespace mxr
