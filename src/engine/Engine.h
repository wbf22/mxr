#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/AudioAsset.h"
#include "engine/AudioInput.h"
#include "engine/AudioNode.h"
#include "engine/MidiInput.h"
#include "engine/PluginHost.h"
#include "engine/SpscQueue.h"
#include "core/Project.h"
#include "core/TempoMap.h"
#include "core/Track.h"

struct ma_device;

namespace mxr {

class Project;

struct RenderClip {
    std::shared_ptr<const AudioClipData> data;
    double startBeats = 0.0;
    double lengthBeats = 0.0;
    // Seconds into the source where the visible window begins (left trim).
    double offsetSeconds = 0.0;
    float gain = 1.0f;
};

struct RenderMidiNote {
    int pitch = 60;
    float velocity = 1.0f;
    double startBeats = 0.0;
    double lengthBeats = 0.25;
};

// Automation lanes driving one plugin parameter. `node` is a stable engine-owned
// instance (instances outlive plans).
struct RenderPluginAutomation {
    AudioNode* node = nullptr;
    std::uint32_t pluginParamId = 0;
    std::vector<AutomationClip> clips;
    // Last value sent, audio thread only. Sending only on change leaves the
    // plugin's own knob free to move while the automation holds steady.
    mutable float lastSent = -1.0f;
};

struct RenderTrack {
    TrackId id = 0;
    std::vector<RenderClip> clips;
    std::vector<RenderMidiNote> notes;
    AudioNode* instrument = nullptr;
    // A bypassed instrument leaves `instrument` null but must not fall back to
    // the built-in test synth.
    bool instrumentBypassed = false;
    std::vector<AudioNode*> inserts;
    // Automation clips baked from the track, each active over its own beat
    // range (a later clip overrides an earlier one in the overlap). Empty means
    // the static value/behavior is used.
    std::vector<AutomationClip> gainAutomation;
    std::vector<AutomationClip> panAutomation;
    std::vector<AutomationClip> pitchAutomation;
    std::vector<RenderPluginAutomation> pluginAutomation;
    mutable std::atomic<float> gain{1.0f};
    mutable std::atomic<float> pan{0.0f};
    // Output gate: false when this track's output must not reach its
    // destination. Set by a mute (which therefore silences everything routed
    // into this track too), or by another track's solo moving this one off the
    // audible path. Precomputed on the control thread from the routing graph.
    mutable std::atomic<bool> outputGate{true};
    // Own-source gate: false when this track's clips/instrument must be silent,
    // even though audio routed in from upstream may still pass through. This is
    // how soloing a child keeps a bus's own generators muted.
    mutable std::atomic<bool> sourceGate{true};
    // Master-bus mute; normal tracks use the gates above instead.
    mutable std::atomic<bool> mute{false};
    // Where this track's output goes: another track's index in RenderPlan::tracks
    // or -1 for the master bus.
    int outputIndex = -1;
    // Plugin delay compensation (see LatencyPaths.h), in samples. The timeline
    // is rendered `readAheadFrames` ahead of the transport; the fader sits
    // `downstreamFrames` ahead. For the master, readAheadFrames is its own
    // insert latency.
    int readAheadFrames = 0;
    int downstreamFrames = 0;
};

struct RenderPlan {
    std::vector<std::unique_ptr<RenderTrack>> tracks;
    // The master bus. Every track's output is summed through its inserts and gain.
    std::unique_ptr<RenderTrack> master;
    std::vector<TempoChange> tempoMap;
    std::vector<TimeSignature> timeSignatures;
    // Processing order (indices into `tracks`) such that every track is handled
    // after the tracks feeding into it. `buses` mirrors `tracks`: one stereo
    // scratch accumulator per track, laid out [left block][right block], each
    // kScratchFrames long.
    std::vector<std::size_t> order;
    // Scratch accumulators, cleared and written by the audio thread each block.
    mutable std::vector<std::vector<float>> buses;
    // Largest track read-ahead: how long to pre-roll before playback starts.
    int maxReadAhead = 0;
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
    // Frees decoded audio no clip in `project` uses. Undo history can point at
    // other assets, so call this only when that history is cleared too (e.g.
    // on opening a project).
    // `alsoKeep` lists clips held elsewhere (the clipboard) whose audio stays.
    void pruneAssets(const Project& project, const std::vector<Clip>& alsoKeep = {});
    std::string createToneAsset(double seconds, double frequency);
    double assetDurationSeconds(const std::string& key) const;
    std::shared_ptr<const AudioClipData> asset(const std::string& key) const {
        return assets_.get(key);
    }

    void rebuildPlan(const Project& project);
    // Fills the time signature, bar and loop fields of `ctx` from its
    // positionBeats. Audio-thread safe.
    void fillMusicalTime(ProcessContext& ctx, const RenderPlan* plan) const;
    void setTrackGain(TrackId id, float gain);
    void syncTrackGains(const Project& project);

    // Offline render of the current plan from beat 0 to `endBeats`, streamed to
    // `sink` as interleaved stereo float frames at the device sample rate.
    // Control thread only. The device must be stopped first: plugin instances
    // are shared with the audio thread, so rendering while it runs would
    // re-enter their DSP. Returns false if there is no plan or nothing to render.
    using AudioSink = std::function<void(const float* interleaved, int frames)>;
    bool renderSong(double endBeats, const AudioSink& sink);

    // Stepped variant of renderSong so the control thread can render in bounded
    // slices and keep the UI responsive. beginRenderSong() starts a session (the
    // device must already be stopped); renderSongChunk() renders up to
    // `maxFrames` output frames and returns true when the song is finished;
    // endRenderSong() tears the session down. renderSongProgress() reports 0..1.
    bool beginRenderSong(double endBeats, const AudioSink& sink);
    bool renderSongChunk(long long maxFrames);
    void endRenderSong();
    float renderSongProgress() const;

    // Whether a hosted plugin instance can open a native editor. Returns true
    // when the instance is not loaded yet (conservative; avoids hiding a valid
    // editor before the first rebuild).
    bool pluginHasEditor(std::uint64_t slotId) const;

    // Opens/closes a hosted plugin's native editor window (control thread).
    bool openPluginEditor(std::uint64_t slotId);
    void closePluginEditor(std::uint64_t slotId);

    // Closes every plugin editor and destroys every hosted instance (control
    // thread). Instances are keyed by slot id and ids restart per project, so
    // this must run before another project is loaded. The plan is dropped too
    // (it points at the instances); the next rebuildPlan recreates both.
    void releaseAllPlugins();

    // Services hosted plugin editor event loops. Call once per control-thread
    // frame.
    void pollPluginEditors();

    // True while at least one hosted plugin editor window is shown. The app uses
    // this to drop vsync (an occluded-window swap can block the frame loop,
    // which would starve the plugin editors' host-driven event loops).
    bool hasOpenPluginEditor() const;

    // Automatable parameters of a hosted plugin and their current normalized
    // values. Control thread only; empty/false when the instance isn't loaded.
    std::vector<PluginParamInfo> pluginParameters(std::uint64_t slotId) const;
    bool pluginParameterValue(std::uint64_t slotId, std::uint32_t paramId, double& out) const;
    bool pluginParameterText(std::uint64_t slotId, std::uint32_t paramId, double normalized,
                             std::string& out) const;
    bool pluginLastTouched(std::uint64_t slotId, std::uint32_t& paramId,
                           std::uint64_t& serial) const;

    // Hosted plugin state (opaque bytes), control thread only.
    bool pluginState(std::uint64_t slotId, std::vector<std::uint8_t>& out) const;
    bool setPluginState(std::uint64_t slotId, const std::vector<std::uint8_t>& data);

    // Live MIDI: `submitMidi` is called from the OS MIDI thread and is safe to
    // call concurrently. `pollMidi` drains recorded input on the control
    // thread. The armed track's instrument is monitored on the audio thread.
    void submitMidi(const MidiEvent& event);
    int pollMidi(MidiEvent* out, int max);
    void setArmedTrack(TrackId id) { armedTrack_.store(id, std::memory_order_release); }
    // While recording MIDI on this track, timeline pitch automation is muted so
    // the live pitch wheel is what's heard.
    void setRecordingTrack(TrackId id) { recordingTrack_.store(id, std::memory_order_release); }

    // MIDI input device picker. `listMidiDevices` enumerates the sources the OS
    // exposes; `selectMidiDevice` reopens the input on a new source (an empty id
    // picks the first available). `midiDeviceId` is the id actually open.
    std::vector<MidiDeviceInfo> listMidiDevices() const { return MidiInput::listDevices(); }
    bool selectMidiDevice(const std::string& deviceId);
    const std::string& midiDeviceId() const { return midiDeviceId_; }

    // Audio input device picker. The selected id is remembered and used by the
    // next audio recording; no capture device is opened until then.
    std::vector<AudioDeviceInfo> listAudioInputDevices() { return audioInput_.listDevices(); }
    bool selectAudioInputDevice(const std::string& deviceId) {
        audioInputDeviceId_ = deviceId;
        return true;
    }
    const std::string& audioInputDeviceId() const { return audioInputDeviceId_; }

    // Control-thread audio recording. `startAudioRecording` opens the selected
    // input and begins buffering captured frames. `pollAudioRecording` drains
    // the capture ring into a buffer and should be called once per control
    // frame. `finishAudioRecording` closes the input and returns the captured
    // samples (or null when nothing was captured).
    bool startAudioRecording(const std::string& deviceId);
    void pollAudioRecording();
    std::shared_ptr<const AudioClipData> finishAudioRecording();
    bool isAudioRecording() const { return recordingAudio_; }
    // Pre-roll used by the most recent playback start, in seconds. Audio
    // captured from the moment play was pressed includes this much from
    // before the transport began moving.
    double lastPrerollSeconds() const {
        return lastPreroll_.load(std::memory_order_relaxed) / sampleRate_;
    }

    // Native channel count of the selected audio input device (0 if unknown).
    int audioInputChannelCount() { return audioInput_.channelCount(audioInputDeviceId_); }

    // Live amplitude envelope of the in-progress recording, per capture channel:
    // one entry per `recordingPeakWindow` frames, appended incrementally by
    // `pollAudioRecording` on the control thread. Empty when not recording.
    const std::vector<float>& recordingPeaks(int channel) const;
    // Number of capture channels in the in-progress recording.
    int recordingChannelCount() const { return audioRecordChannels_; }
    std::size_t recordingPeakWindow() const { return kWaveformWindow; }
    double recordingSampleRate() const { return audioRecordSampleRate_; }

    // Frames per amplitude bucket shared by the live and committed waveform
    // renderers so both look identical.
    static constexpr std::size_t kWaveformWindow = 1024;

    // Stores captured audio as an asset and returns its key.
    std::string storeRecordedAudio(std::shared_ptr<const AudioClipData> data);

    // Live MIDI produced on the control thread (e.g. the on-screen keyboard),
    // monitored on the audio thread.
    void queueLocalMidi(const MidiEvent& event) { localMidi_.push(event); }

    void addPluginHost(PluginHost* host) {
        if (host) pluginHosts_.push_back(host);
    }

private:
    static void dataCallback(ma_device* device, void* output, const void* input,
                             std::uint32_t frameCount);

    static constexpr int kScratchChannels = 2;
    static constexpr int kScratchFrames = 4096;

    void render(float* interleaved, int channels, int frames);
    void renderTrackSources(const RenderTrack& track, const std::vector<TempoChange>& tempoMap,
                            double segmentStartSeconds, int frames, float* const* scratch,
                            bool synthMidi);
    // Runs one track's instrument/sources through its inserts and gain, then
    // forwards the result to its routing destination (another track's bus or the
    // master scratch). `renderTimeline` includes timeline clips/notes; when
    // false only the live instrument is rendered. `injectLiveMidi` feeds the
    // armed track's live MIDI at the start of the block.
    // `compensate` renders the timeline ahead by each track's path latency
    // (plugin delay compensation); off while looping until loop wrap supports it.
    void processTrack(const RenderPlan& plan, std::size_t index,
                      const std::vector<TempoChange>& tempoMap, double segmentStartSeconds,
                      int count, const ProcessContext& ctx, bool renderTimeline,
                      bool injectLiveMidi, bool compensate = false);
    void renderInstrumentMidi(const RenderTrack& track, const std::vector<TempoChange>& tempoMap,
                              double segmentStartSeconds, int frames, const ProcessContext& ctx);
    void renderIdle(float* interleaved, int channels, int frames);
    void flushNotesOff(float* interleaved, int channels, int frames);
    // At a loop seam or a seek while playing, sends note-offs for instrument
    // notes sustaining at `seconds` so they do not hang when playback jumps.
    void releaseNotesSustainingAt(const RenderPlan& plan,
                                  const std::vector<TempoChange>& tempoMap, double seconds,
                                  bool compensate);
    // After a plan change (a clip/note removed, moved, or reassigned while
    // playing), queues note-offs for notes that were sounding under the old plan
    // but are gone from the new one, so they do not hang until transport stop.
    // Control thread only; the audio thread sends the queued events.
    void queueNoteOffsForRemovedNotes(const RenderPlan& previous, const RenderPlan& next);
    void startMidiInput();

    // Metronome: two pre-rendered clicks (accented downbeat and regular beat)
    // mixed into the output while the transport is playing. All state is owned
    // by the audio thread except the enabled flag, which is read from Transport.
    void buildMetronomeClicks();
    void resetMetronomeSchedule(double beat);
    void renderMetronome(float* interleaved, int channels, int frames, double beatAtStart,
                         double framesPerBeat);
    // Runs the accumulated master-bus scratch through the master inserts and
    // gain, then mixes it into the interleaved output.
    void applyMaster(const RenderPlan* plan, float* interleaved, int channels, int count,
                     const ProcessContext& ctx, bool compensate = false);
    // Recomputes each plan track's gain and output-audibility (mute/solo
    // evaluated over the routing graph). Control thread only.
    void applyTrackStates(const RenderPlan& plan, const Project& project);
    void collectGarbage(std::uint64_t generation);

    Project& project_;
    AssetLibrary assets_;
    ma_device* device_ = nullptr;
    double sampleRate_ = 48000.0;
    bool running_ = false;
    bool wasPlaying_ = false;
    // Frames of silent pre-roll left before the transport starts moving, so
    // read-ahead tracks have rendered up to the start position.
    int prerollRemaining_ = 0;
    std::atomic<int> lastPreroll_{0};
    // Plugin latencies the current plan was built with (control thread); a
    // change triggers a rebuild.
    std::map<std::uint64_t, int> latencySnapshot_;

    std::atomic<const RenderPlan*> plan_{nullptr};
    std::vector<std::pair<const RenderPlan*, std::uint64_t>> retired_;
    std::atomic<std::uint64_t> audioBlocks_{0};

    std::vector<PluginHost*> pluginHosts_;
    std::map<std::uint64_t, std::unique_ptr<AudioNode>> pluginInstances_;

    MidiInput midiInput_;
    std::string midiDeviceId_;
    SpscQueue<MidiEvent, 256> recordMidi_;  // MIDI thread -> control thread
    SpscQueue<MidiEvent, 256> monitorMidi_; // MIDI thread -> audio thread
    SpscQueue<MidiEvent, 256> localMidi_;   // control thread -> audio thread
    std::atomic<TrackId> armedTrack_{0};
    std::atomic<TrackId> recordingTrack_{0};
    MidiEvent liveMidi_[64];
    int liveMidiCount_ = 0;

    // Targeted note-offs from a plan edit, delivered to a specific instrument
    // (control thread -> audio thread). AudioNode pointers stay valid because
    // plugin instances outlive their plan slots.
    struct QueuedNoteOff {
        AudioNode* node;
        int pitch;
    };
    SpscQueue<QueuedNoteOff, 256> pendingNoteOffs_;

    // Audio capture/recording. The capture callback runs on the input device's
    // audio thread and pushes into `audioRecordQueue_`; the control thread
    // drains it in `pollAudioRecording`.
    AudioInput audioInput_;
    std::string audioInputDeviceId_;
    bool recordingAudio_ = false;
    double audioRecordSampleRate_ = 48000.0;
    int audioRecordChannels_ = 2;
    std::unique_ptr<SpscQueue<float, (1u << 18)>> audioRecordQueue_;
    std::vector<float> audioRecordData_;
    std::vector<std::vector<float>> audioRecordPeaks_;
    std::size_t audioRecordPeakScanned_ = 0;
    std::size_t audioRecordPartialCount_ = 0;
    std::vector<float> audioRecordPartialPeak_;
    std::uint64_t recordAssetCounter_ = 0;

    std::vector<float> scratch_[kScratchChannels];
    std::vector<float> masterScratch_[kScratchChannels];

    // Stepped offline render session state (control thread only).
    bool offlineActive_ = false;
    const RenderPlan* offlinePlan_ = nullptr;
    double offlineTotalFrames_ = 0.0;
    double offlineRenderedFrames_ = 0.0;
    double offlineBeats_ = 0.0;
    double offlineSeconds_ = 0.0;
    int offlinePreroll_ = 0;
    std::vector<float> offlineBlock_;
    AudioSink offlineSink_;

    std::vector<float> metroAccent_;
    std::vector<float> metroTick_;
    const std::vector<float>* metroClick_ = nullptr;
    int metroSample_ = 0;
    double metroNextBeat_ = 0.0;
    bool metroScheduleSet_ = false;
    double lastRenderEndBeat_ = 0.0;
    bool lastRenderCompensated_ = false;
};

} // namespace mxr
