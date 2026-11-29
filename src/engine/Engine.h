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
#include "engine/PluginHost.h"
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
    double frequency = 440.0;
    double startBeats = 0.0;
    double lengthBeats = 0.25;
    float gain = 0.3f;
};

struct RenderTrack {
    TrackId id = 0;
    std::vector<RenderClip> clips;
    std::vector<RenderMidiNote> notes;
    std::vector<AudioNode*> inserts;
    mutable std::atomic<float> gain{1.0f};
};

struct RenderPlan {
    std::vector<std::unique_ptr<RenderTrack>> tracks;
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

    void rebuildPlan(const Project& project);
    void setTrackGain(TrackId id, float gain);
    void syncTrackGains(const Project& project);

    void setPluginHost(PluginHost* host) { pluginHost_ = host; }

private:
    static void dataCallback(ma_device* device, void* output, const void* input,
                             std::uint32_t frameCount);

    static constexpr int kScratchChannels = 2;
    static constexpr int kScratchFrames = 4096;

    void render(float* interleaved, int channels, int frames);
    void renderTrackSources(const RenderTrack& track, double segmentStartFrame, int frames,
                            double framesPerBeat, float* const* scratch);
    void collectGarbage(std::uint64_t generation);

    Project& project_;
    AssetLibrary assets_;
    ma_device* device_ = nullptr;
    double sampleRate_ = 48000.0;
    bool running_ = false;

    std::atomic<const RenderPlan*> plan_{nullptr};
    std::vector<std::pair<const RenderPlan*, std::uint64_t>> retired_;
    std::atomic<std::uint64_t> audioBlocks_{0};

    PluginHost* pluginHost_ = nullptr;
    std::map<std::uint64_t, std::unique_ptr<AudioNode>> pluginInstances_;

    std::vector<float> scratch_[kScratchChannels];
};

} // namespace mxr
