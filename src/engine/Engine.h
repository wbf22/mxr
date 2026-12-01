#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/AudioAsset.h"
#include "engine/AudioNode.h"
#include "engine/MidiInput.h"
#include "engine/PluginHost.h"
#include "engine/SpscQueue.h"
#include "core/TempoMap.h"
#include "core/Track.h"

struct ma_device;

namespace mxr {

class Project;

struct RenderClip {
    std::shared_ptr<const AudioClipData> data;
    double startBeats = 0.0;
    double lengthBeats = 0.0;
    float gain = 1.0f;
};

struct RenderMidiNote {
    int pitch = 60;
    float velocity = 1.0f;
    double startBeats = 0.0;
    double lengthBeats = 0.25;
};

struct RenderTrack {
    TrackId id = 0;
    std::vector<RenderClip> clips;
    std::vector<RenderMidiNote> notes;
    AudioNode* instrument = nullptr;
    std::vector<AudioNode*> inserts;
    mutable std::atomic<float> gain{1.0f};
};

struct RenderPlan {
    std::vector<std::unique_ptr<RenderTrack>> tracks;
    std::vector<TempoChange> tempoMap;
};

class Engine {
public:
    explicit Engine(Project& project);
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool start();
    void stop();

    double sampleRate() const { return sampleRate_; }
    bool isRunning() const { return running_; }

    bool loadFileAsset(const std::string& path);
    std::string createToneAsset(double seconds, double frequency);
    double assetDurationSeconds(const std::string& key) const;
    std::shared_ptr<const AudioClipData> asset(const std::string& key) const {
        return assets_.get(key);
    }

    void rebuildPlan(const Project& project);
    void setTrackGain(TrackId id, float gain);
    void syncTrackGains(const Project& project);

    // Opens/closes a hosted plugin's native editor window (control thread).
    bool openPluginEditor(std::uint64_t slotId);
    void closePluginEditor(std::uint64_t slotId);

    // Services hosted plugin editor event loops. Call once per control-thread
    // frame.
    void pollPluginEditors();

    // Hosted plugin state (opaque bytes), control thread only.
    bool pluginState(std::uint64_t slotId, std::vector<std::uint8_t>& out) const;
    bool setPluginState(std::uint64_t slotId, const std::vector<std::uint8_t>& data);

    // Live MIDI: `submitMidi` is called from the OS MIDI thread and is safe to
    // call concurrently. `pollMidi` drains recorded input on the control
    // thread. The armed track's instrument is monitored on the audio thread.
    void submitMidi(const MidiEvent& event);
    int pollMidi(MidiEvent* out, int max);
    void setArmedTrack(TrackId id) { armedTrack_.store(id, std::memory_order_release); }

    // Live MIDI produced on the control thread (e.g. the on-screen keyboard),
    // monitored on the audio thread.
    void queueLocalMidi(const MidiEvent& event) { localMidi_.push(event); }

    void setPluginHost(PluginHost* host) { pluginHost_ = host; }

private:
    static void dataCallback(ma_device* device, void* output, const void* input,
                             std::uint32_t frameCount);

    static constexpr int kScratchChannels = 2;
    static constexpr int kScratchFrames = 4096;

    void render(float* interleaved, int channels, int frames);
    void renderTrackSources(const RenderTrack& track, const std::vector<TempoChange>& tempoMap,
                            double segmentStartSeconds, int frames, float* const* scratch,
                            bool synthMidi);
    void renderInstrumentMidi(const RenderTrack& track, const std::vector<TempoChange>& tempoMap,
                              double segmentStartSeconds, int frames, const ProcessContext& ctx);
    void renderIdle(float* interleaved, int channels, int frames);
    void flushNotesOff(float* interleaved, int channels, int frames);
    void collectGarbage(std::uint64_t generation);

    Project& project_;
    AssetLibrary assets_;
    ma_device* device_ = nullptr;
    double sampleRate_ = 48000.0;
    bool running_ = false;
    bool wasPlaying_ = false;

    std::atomic<const RenderPlan*> plan_{nullptr};
    std::vector<std::pair<const RenderPlan*, std::uint64_t>> retired_;
    std::atomic<std::uint64_t> audioBlocks_{0};

    PluginHost* pluginHost_ = nullptr;
    std::map<std::uint64_t, std::unique_ptr<AudioNode>> pluginInstances_;

    MidiInput midiInput_;
    SpscQueue<MidiEvent, 256> recordMidi_;  // MIDI thread -> control thread
    SpscQueue<MidiEvent, 256> monitorMidi_; // MIDI thread -> audio thread
    SpscQueue<MidiEvent, 256> localMidi_;   // control thread -> audio thread
    std::atomic<TrackId> armedTrack_{0};
    MidiEvent liveMidi_[64];
    int liveMidiCount_ = 0;

    std::vector<float> scratch_[kScratchChannels];
};

} // namespace mxr
