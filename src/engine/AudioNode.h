#pragma once

#include <atomic>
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
    // Musical position for tempo-synced plugins, all in quarter-note beats.
    int timeSigNumerator = 4;
    int timeSigDenominator = 4;
    double barStartBeats = 0.0;
    int barNumber = 0;  // zero-based, counted across signature changes
    bool looping = false;
    double loopStartBeats = 0.0;
    double loopEndBeats = 0.0;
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

// Bumped whenever the user edits a parameter in a plugin's own window. The host
// uses it to find the most recently touched parameter ("learn") and to notice
// plugin edits made since the last save.
inline std::atomic<std::uint64_t>& pluginParamTouchCounter() {
    static std::atomic<std::uint64_t> counter{0};
    return counter;
}

// The last parameter the user touched on one plugin. Written from whatever
// thread the plugin reports the edit on; read on the control thread.
struct ParamTouch {
    std::atomic<std::uint32_t> id{0};
    std::atomic<std::uint64_t> serial{0};

    void record(std::uint32_t paramId) {
        id.store(paramId, std::memory_order_relaxed);
        serial.store(pluginParamTouchCounter().fetch_add(1, std::memory_order_relaxed) + 1,
                     std::memory_order_release);
    }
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

    // Processing delay the node adds, in samples (lookahead, linear-phase
    // filters...). Control thread only; may change while running.
    virtual int latencySamples() const { return 0; }

    // Automatable parameters, values normalized to 0..1. Control thread only.
    virtual std::vector<PluginParamInfo> parameters() const { return {}; }
    virtual bool parameterValue(std::uint32_t /*id*/, double& /*normalized*/) const {
        return false;
    }
    // Audio thread: queues a value that takes effect on the next process()
    // call. Must not allocate or lock.
    virtual void setParameter(std::uint32_t /*id*/, double /*normalized*/) {}
    // The plugin's own display text for a normalized value ("2.4 kHz").
    // Control thread only.
    virtual bool parameterText(std::uint32_t /*id*/, double /*normalized*/,
                               std::string& /*out*/) const {
        return false;
    }
    // The parameter most recently edited in the plugin's own window; `serial`
    // orders touches across plugins (0 = never touched).
    virtual bool lastTouchedParameter(std::uint32_t& /*id*/, std::uint64_t& /*serial*/) const {
        return false;
    }

    // Serialized plugin state (opaque bytes). Control thread only.
    virtual bool getState(std::vector<std::uint8_t>& /*out*/) const { return false; }
    virtual bool setState(const std::vector<std::uint8_t>& /*data*/) { return false; }
};

} // namespace mxr
