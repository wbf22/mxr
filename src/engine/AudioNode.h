#pragma once

#include <cstdint>
#include <vector>

namespace mxr {

struct ProcessContext {
    double sampleRate = 48000.0;
    int blockSize = 0;
    double positionBeats = 0.0;
    double beatsPerBlock = 0.0;
    double tempo = 120.0;
    double samplePosition = 0.0;
    bool playing = false;
};

struct MidiEvent {
    enum class Type { NoteOn, NoteOff, PitchBend, ControlChange };

    Type type = Type::NoteOn;
    int channel = 0;
    int pitch = 60;
    float velocity = 1.0f;
    // ControlChange: `controller` is the CC number, `value` the 7-bit value.
    // PitchBend: `value` is the 14-bit bend (0..16383, center 8192).
    int controller = 0;
    int value = 0;
    int sampleOffset = 0;
};

class AudioNode {
public:
    virtual ~AudioNode() = default;

    virtual void prepare(double sampleRate, int blockSize) = 0;
    virtual void process(const ProcessContext& ctx, float* const* channels, int numChannels,
                         int numFrames) = 0;

    // Instruments consume MIDI; effects leave these at their defaults.
    virtual bool acceptsMidi() const { return false; }
    virtual void processMidi(const ProcessContext& /*ctx*/, const MidiEvent* /*events*/,
                             int /*count*/) {}
    virtual void allNotesOff() {}

    // Native editor window. Call only from the control thread.
    virtual bool hasEditor() const { return false; }
    virtual bool openEditor() { return false; }
    virtual void closeEditor() {}
    // Whether the editor window is currently shown. Control thread only.
    virtual bool isEditorOpen() const { return false; }
    // Per-frame editor event servicing. Control thread only.
    virtual void tickEditor() {}

    // Serialized plugin state (opaque bytes). Control thread only.
    virtual bool getState(std::vector<std::uint8_t>& /*out*/) const { return false; }
    virtual bool setState(const std::vector<std::uint8_t>& /*data*/) { return false; }
};

} // namespace mxr
