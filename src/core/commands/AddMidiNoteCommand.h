#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class AddMidiNoteCommand : public Command {
public:
    AddMidiNoteCommand(TrackId trackId, ClipId clipId, MidiNote note,
                       std::string label = "Add note")
        : trackId_(trackId), clipId_(clipId), note_(std::move(note)), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (note_.id == 0) note_.id = project.allocId();
        project.addMidiNote(trackId_, clipId_, note_);
    }

    void revert(Project& project) override {
        project.removeMidiNote(trackId_, clipId_, note_.id);
    }

    std::string name() const override { return label_; }

    std::uint64_t noteId() const { return note_.id; }

private:
    TrackId trackId_;
    ClipId clipId_;
    MidiNote note_;
    std::string label_;
};

} // namespace mxr
