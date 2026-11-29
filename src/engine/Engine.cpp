#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "engine/Engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/Project.h"

namespace mxr {
namespace {

constexpr double kTwoPi = 6.283185307179586;

double midiFrequency(int pitch) {
    return 440.0 * std::pow(2.0, (pitch - 69) / 12.0);
}

} // namespace

Engine::Engine(Project& project) : project_(project) {
    for (auto& channel : scratch_) {
        channel.assign(kScratchFrames, 0.0f);
    }

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = 48000;
    config.dataCallback = &Engine::dataCallback;
    config.pUserData = this;

    device_ = new ma_device();
    if (ma_device_init(nullptr, &config, device_) != MA_SUCCESS) {
        delete device_;
        device_ = nullptr;
        return;
    }
    sampleRate_ = static_cast<double>(device_->sampleRate);
}

Engine::~Engine() {
    stop();
    if (device_) {
        ma_device_uninit(device_);
        delete device_;
        device_ = nullptr;
    }
    delete plan_.exchange(nullptr, std::memory_order_acq_rel);
    for (const auto& entry : retired_) {
        delete entry.first;
    }
    retired_.clear();
}

bool Engine::start() {
    if (!device_) return false;
    if (ma_device_start(device_) != MA_SUCCESS) return false;
    running_ = true;
    return true;
}

void Engine::stop() {
    if (device_ && running_) {
        ma_device_stop(device_);
        running_ = false;
    }
}

void Engine::dataCallback(ma_device* device, void* output, const void* /*input*/,
                          std::uint32_t frameCount) {
    auto* self = static_cast<Engine*>(device->pUserData);
    const int channels = static_cast<int>(device->playback.channels);
    float* out = static_cast<float*>(output);

    std::memset(out, 0, static_cast<std::size_t>(frameCount) * channels * sizeof(float));
    self->render(out, channels, static_cast<int>(frameCount));
}

void Engine::renderTrackSources(const RenderTrack& track, double segmentStartFrame, int frames,
                                double framesPerBeat, float* const* scratch) {
    const double segmentEndFrame = segmentStartFrame + frames;

    for (const RenderClip& clip : track.clips) {
        if (!clip.data) continue;

        const double clipStart = clip.startBeats * framesPerBeat;
        const double clipEnd = clipStart + clip.lengthBeats * framesPerBeat;
        if (clipEnd <= segmentStartFrame || clipStart >= segmentEndFrame) continue;

        const long long firstSample = static_cast<long long>(
            std::max(0.0, std::ceil(clipStart - segmentStartFrame)));
        const long long lastSample = static_cast<long long>(
            std::min(static_cast<double>(frames), std::floor(clipEnd - segmentStartFrame)));

        const std::size_t assetFrames = clip.data->frameCount();
        const int assetChannels = clip.data->channels;
        const float gain = clip.gain;

        for (long long i = firstSample; i < lastSample; ++i) {
            const long long assetFrame = static_cast<long long>(
                segmentStartFrame + static_cast<double>(i) - clipStart);
            if (assetFrame < 0 || static_cast<std::size_t>(assetFrame) >= assetFrames) continue;

            const float* src =
                &clip.data->samples[static_cast<std::size_t>(assetFrame) * assetChannels];
            scratch[0][i] += src[0] * gain;
            scratch[1][i] += (assetChannels > 1 ? src[1] : src[0]) * gain;
        }
    }

    for (const RenderMidiNote& note : track.notes) {
        const double noteStart = note.startBeats * framesPerBeat;
        const double noteEnd = noteStart + note.lengthBeats * framesPerBeat;
        if (noteEnd <= segmentStartFrame || noteStart >= segmentEndFrame) continue;

        const double noteFrames = noteEnd - noteStart;
        const long long first = static_cast<long long>(
            std::max(0.0, std::ceil(noteStart - segmentStartFrame)));
        const long long last = static_cast<long long>(
            std::min(static_cast<double>(frames), std::floor(noteEnd - segmentStartFrame)));
        const double fadeFrames = std::min(0.005 * sampleRate_, noteFrames * 0.5);
        const float gain = note.gain;

        for (long long i = first; i < last; ++i) {
            const double pos = segmentStartFrame + static_cast<double>(i) - noteStart;
            double envelope = 1.0;
            if (fadeFrames > 0.0) {
                if (pos < fadeFrames) {
                    envelope = pos / fadeFrames;
                } else if (noteFrames - pos < fadeFrames) {
                    envelope = (noteFrames - pos) / fadeFrames;
                }
            }
            const float sample = static_cast<float>(
                gain * envelope * std::sin(kTwoPi * note.frequency * pos / sampleRate_));
            scratch[0][i] += sample;
            scratch[1][i] += sample;
        }
    }
}

void Engine::render(float* interleaved, int channels, int frames) {
    audioBlocks_.fetch_add(1, std::memory_order_release);

    Transport& transport = project_.transport();
    if (!transport.playing.load()) return;

    const double tempo = transport.tempo.load();
    if (tempo <= 0.0) return;

    const double positionBeats = transport.positionBeats.load();
    const double framesPerBeat = sampleRate_ * 60.0 / tempo;
    const double blockStartFrame = positionBeats * framesPerBeat;

    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    if (plan) {
        for (int base = 0; base < frames; base += kScratchFrames) {
            const int count = std::min(kScratchFrames, frames - base);
            const double segmentStartFrame = blockStartFrame + base;
            float* scratch[kScratchChannels] = {scratch_[0].data(), scratch_[1].data()};

            for (const auto& track : plan->tracks) {
                std::memset(scratch[0], 0, sizeof(float) * static_cast<std::size_t>(count));
                std::memset(scratch[1], 0, sizeof(float) * static_cast<std::size_t>(count));

                renderTrackSources(*track, segmentStartFrame, count, framesPerBeat, scratch);

                ProcessContext ctx;
                ctx.sampleRate = sampleRate_;
                ctx.blockSize = count;
                ctx.positionBeats = segmentStartFrame / framesPerBeat;
                ctx.beatsPerBlock = count / framesPerBeat;
                ctx.tempo = tempo;
                ctx.samplePosition = segmentStartFrame;
                ctx.playing = true;
                for (AudioNode* insert : track->inserts) {
                    if (insert) insert->process(ctx, scratch, kScratchChannels, count);
                }

                const float gain = track->gain.load(std::memory_order_relaxed);
                for (int i = 0; i < count; ++i) {
                    interleaved[(base + i) * channels] += scratch[0][i] * gain;
                    if (channels > 1) {
                        interleaved[(base + i) * channels + 1] += scratch[1][i] * gain;
                    }
                }
            }
        }
    }

    transport.positionBeats.store(positionBeats + frames / framesPerBeat);
}

bool Engine::loadFileAsset(const std::string& path) {
    return assets_.loadFile(path, sampleRate_);
}

std::string Engine::createToneAsset(double seconds, double frequency) {
    return assets_.createTone(seconds, frequency, sampleRate_);
}

double Engine::assetDurationSeconds(const std::string& key) const {
    return assets_.durationSeconds(key);
}

void Engine::rebuildPlan(const Project& project) {
    auto* next = new RenderPlan();
    next->tracks.reserve(project.tracks().size());

    for (const Track& track : project.tracks()) {
        auto renderTrack = std::make_unique<RenderTrack>();
        renderTrack->id = track.id;
        renderTrack->gain.store(project.params().value(track.volumeParam),
                                std::memory_order_relaxed);
        renderTrack->clips.reserve(track.clips.size());

        for (const Clip& clip : track.clips) {
            if (clip.type == ClipType::Midi) {
                for (const MidiNote& note : clip.notes) {
                    RenderMidiNote renderNote;
                    renderNote.frequency = midiFrequency(note.pitch);
                    renderNote.startBeats = clip.startBeats + note.startBeats;
                    renderNote.lengthBeats = note.lengthBeats;
                    renderNote.gain = 0.3f * (note.velocity > 0.0f ? note.velocity : 1.0f);
                    renderTrack->notes.push_back(renderNote);
                }
                continue;
            }

            auto data = assets_.get(clip.source);
            if (!data) continue;

            RenderClip renderClip;
            renderClip.data = std::move(data);
            renderClip.startBeats = clip.startBeats;
            renderClip.lengthBeats = clip.lengthBeats;
            renderClip.gain = 1.0f;
            renderTrack->clips.push_back(std::move(renderClip));
        }

        // Instances outlive removal: old plans may still reference them for a callback.
        for (const PluginSlot& slot : track.inserts) {
            auto it = pluginInstances_.find(slot.id);
            if (it == pluginInstances_.end() && pluginHost_) {
                PluginInfo info;
                info.id = slot.pluginId;
                info.name = slot.name;
                info.format = "VST3";
                info.path = slot.path;
                info.uid = slot.uid;
                auto instance = pluginHost_->createInstance(info, sampleRate_, kScratchFrames);
                if (instance) {
                    it = pluginInstances_.emplace(slot.id, std::move(instance)).first;
                }
            }
            if (it != pluginInstances_.end()) {
                renderTrack->inserts.push_back(it->second.get());
            }
        }

        next->tracks.push_back(std::move(renderTrack));
    }

    const RenderPlan* old = plan_.exchange(next, std::memory_order_acq_rel);
    const std::uint64_t generation = audioBlocks_.load(std::memory_order_acquire);
    if (old) {
        retired_.emplace_back(old, generation);
    }
    collectGarbage(generation);
}

void Engine::setTrackGain(TrackId id, float gain) {
    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    if (!plan) return;
    for (const auto& track : plan->tracks) {
        if (track->id == id) {
            track->gain.store(gain, std::memory_order_relaxed);
            return;
        }
    }
}

void Engine::syncTrackGains(const Project& project) {
    for (const Track& track : project.tracks()) {
        setTrackGain(track.id, project.params().value(track.volumeParam));
    }
}

void Engine::collectGarbage(std::uint64_t generation) {
    auto it = std::remove_if(
        retired_.begin(), retired_.end(),
        [generation](const std::pair<const RenderPlan*, std::uint64_t>& entry) {
            if (entry.second < generation) {
                delete entry.first;
                return true;
            }
            return false;
        });
    retired_.erase(it, retired_.end());
}

} // namespace mxr
