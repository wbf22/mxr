#pragma once

#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

// Edits an existing note's position, length, and/or pitch. Captures the note's
// previous state on first apply so revert() restores it.
class MoveMidiNoteCommand : public Command {
public:
    MoveMidiNoteCommand(TrackId trackId, ClipId clipId, MidiNote note,
                        std::string label = "Edit note")
        : trackId_(trackId), clipId_(clipId), note_(std::move(note)), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (!captured_) {
            if (const MidiNote* existing = project.findMidiNote(trackId_, clipId_, note_.id)) {
                original_ = *existing;
                captured_ = true;
            }
        }
        project.updateMidiNote(trackId_, clipId_, note_);
    }

    void revert(Project& project) override {
        if (captured_) project.updateMidiNote(trackId_, clipId_, original_);
    }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    ClipId clipId_;
    MidiNote note_;
    MidiNote original_;
    bool captured_ = false;
    std::string label_;
};

} // namespace mxr
