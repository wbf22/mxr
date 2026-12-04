#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/AudioNode.h"

namespace mxr {

struct MidiInputImpl;

struct MidiDeviceInfo {
    std::string id;
    std::string name;

    bool operator==(const MidiDeviceInfo& other) const {
        return id == other.id && name == other.name;
    }
};

// Receives MIDI from OS-exposed input sources (CoreMIDI on macOS, raw ALSA on
// Linux) and forwards note, pitch-bend and control-change messages to a
// callback. The callback runs on the MIDI/OS thread, so it must be real-time
// safe (no allocation or locking).
class MidiInput {
public:
    using Callback = std::function<void(const MidiEvent&)>;

    MidiInput();
    ~MidiInput();

    MidiInput(const MidiInput&) = delete;
    MidiInput& operator=(const MidiInput&) = delete;

    // Enumerates the MIDI input sources currently visible to the OS. Safe to
    // call on the control thread at any time.
    static std::vector<MidiDeviceInfo> listDevices();

    // Opens `deviceId` and forwards note messages to `callback` (which runs on
    // the MIDI/OS thread). An empty `deviceId` selects the first available
    // source. Returns false when no source could be opened.
    bool start(Callback callback, const std::string& deviceId = std::string());
    void stop();

    // The id of the currently open device, or an empty string when none.
    const std::string& currentDevice() const;

private:
    std::unique_ptr<MidiInputImpl> impl_;
};

} // namespace mxr
