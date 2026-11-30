#pragma once

#include <functional>
#include <memory>

#include "engine/AudioNode.h"

namespace mxr {

struct MidiInputImpl;

// Receives MIDI from OS-exposed input sources (CoreMIDI on macOS) and forwards
// note messages to a callback. The callback runs on the MIDI/OS thread, so it
// must be real-time safe (no allocation or locking).
class MidiInput {
public:
    using Callback = std::function<void(const MidiEvent&)>;

    MidiInput();
    ~MidiInput();

    MidiInput(const MidiInput&) = delete;
    MidiInput& operator=(const MidiInput&) = delete;

    bool start(Callback callback);
    void stop();

private:
    std::unique_ptr<MidiInputImpl> impl_;
};

} // namespace mxr
