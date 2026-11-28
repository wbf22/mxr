#pragma once

#include <string>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class AddTrackCommand : public Command {
public:
    AddTrackCommand(TrackId id, std::string name, std::string label = "Add track")
        : id_(id), name_(std::move(name)), label_(std::move(label)) {}

    void apply(Project& project) override { project.insertTrack(id_, name_); }

    void revert(Project& project) override { project.removeTrack(id_); }

    std::string name() const override { return label_; }

    TrackId trackId() const { return id_; }

private:
    TrackId id_;
    std::string name_;
    std::string label_;
};

} // namespace mxr
