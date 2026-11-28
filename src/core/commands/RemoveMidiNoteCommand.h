#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class RemoveMidiNoteCommand : public Command {
public:
    RemoveMidiNoteCommand(TrackId trackId, ClipId clipId, std::uint64_t noteId,
                          std::string label = "Remove note")
        : trackId_(trackId), clipId_(clipId), noteId_(noteId), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (const Clip* clip = project.findClip(trackId_, clipId_)) {
            for (const MidiNote& note : clip->notes) {
                if (note.id == noteId_) {
                    removed_ = note;
                    captured_ = true;
                    break;
                }
            }
        }
        project.removeMidiNote(trackId_, clipId_, noteId_);
    }

    void revert(Project& project) override {
        if (captured_) project.addMidiNote(trackId_, clipId_, removed_);
    }

    std::string name() const override { return label_; }

private:
    TrackId trackId_;
    ClipId clipId_;
    std::uint64_t noteId_;
    MidiNote removed_;
    bool captured_ = false;
    std::string label_;
};

} // namespace mxr
