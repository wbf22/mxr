#pragma once

#include <cstdint>
#include <string>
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

// An automatable plugin parameter. `id` is the plugin's own stable id (VST3
// ParamID / CLAP clap_id), so it survives save/load and plugin reloads.
struct PluginParamInfo {
    std::uint32_t id = 0;
    std::string name;
    double defaultValue = 0.0;  // normalized 0..1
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

    // Automatable parameters, values normalized to 0..1. Control thread only.
    virtual std::vector<PluginParamInfo> parameters() const { return {}; }
    virtual bool parameterValue(std::uint32_t /*id*/, double& /*normalized*/) const {
        return false;
    }
    // Audio thread: queues a value that takes effect on the next process()
    // call. Must not allocate or lock.
    virtual void setParameter(std::uint32_t /*id*/, double /*normalized*/) {}

    // Serialized plugin state (opaque bytes). Control thread only.
    virtual bool getState(std::vector<std::uint8_t>& /*out*/) const { return false; }
    virtual bool setState(const std::vector<std::uint8_t>& /*data*/) { return false; }
};

} // namespace mxr
