#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "engine/Engine.h"

#include "engine/LatencyPaths.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include "core/Project.h"

namespace mxr {
namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr double kClipEdgeFadeSeconds = 0.003;

double midiFrequency(int pitch) {
    return 440.0 * std::pow(2.0, (pitch - 69) / 12.0);
}

// beatsAtTime clamps negative times to 0; pre-roll and count-in need them
// extended at the starting tempo instead.
double beatsAtSeconds(const std::vector<TempoChange>& map, double seconds) {
    if (seconds >= 0.0) return beatsAtTime(map, seconds);
    const double bpm = map.empty() ? 120.0 : map.front().bpm;
    return seconds * bpm / 60.0;
}

// Plugins never get more than this much compensation; a plugin reporting an
// absurd latency would otherwise stall playback start in pre-roll.
constexpr double kMaxPluginLatencySeconds = 1.0;

// The time signature in effect at `beats` for a sorted signature list.
const TimeSignature& signatureAt(const std::vector<TimeSignature>& signatures, double beats) {
    const TimeSignature* found = &signatures.front();
    for (const TimeSignature& ts : signatures) {
        if (ts.positionBeats <= beats + 1e-9) {
            found = &ts;
        } else {
            break;
        }
    }
    return *found;
}

} // namespace

Engine::Engine(Project& project) : project_(project) {
    for (auto& channel : scratch_) {
        channel.assign(kScratchFrames, 0.0f);
    }
    for (auto& channel : masterScratch_) {
        channel.assign(kScratchFrames, 0.0f);
    }

    audioRecordQueue_ = std::make_unique<SpscQueue<float, (1u << 18)>>();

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
    buildMetronomeClicks();
}

Engine::~Engine() {
    stop();
    for (auto& entry : pluginInstances_) entry.second->closeEditor();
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
    startMidiInput();
    return true;
}

void Engine::startMidiInput() {
    midiInput_.start([this](const MidiEvent& event) { submitMidi(event); }, midiDeviceId_);
    midiDeviceId_ = midiInput_.currentDevice();
}

bool Engine::selectMidiDevice(const std::string& deviceId) {
    const bool ok = midiInput_.start([this](const MidiEvent& event) { submitMidi(event); }, deviceId);
    midiDeviceId_ = midiInput_.currentDevice();
    return ok;
}

void Engine::stop() {
    midiInput_.stop();
    if (device_ && running_) {
        ma_device_stop(device_);
        running_ = false;
    }
}

bool Engine::startAudioRecording(const std::string& deviceId) {
    audioRecordQueue_ = std::make_unique<SpscQueue<float, (1u << 18)>>();
    audioRecordData_.clear();
    audioRecordPeaks_.clear();
    audioRecordPeakScanned_ = 0;
    audioRecordPartialCount_ = 0;
    audioRecordPartialPeak_.clear();
    audioRecordSampleRate_ = sampleRate_;

    // Capture every native channel so the routing dialog can split them across
    // tracks. Fall back to fewer channels when the full set can't be opened.
    int channels = audioInput_.channelCount(deviceId);
    if (channels <= 0) channels = 1;
    if (channels > 64) channels = 64;
    recordingAudio_ = true;

    SpscQueue<float, (1u << 18)>* queue = audioRecordQueue_.get();
    auto openDevice = [&](int count) {
        audioRecordChannels_ = count;
        audioRecordPeaks_.assign(static_cast<std::size_t>(count), {});
        audioRecordPartialPeak_.assign(static_cast<std::size_t>(count), 0.0f);
        return audioInput_.start(
            [queue](const float* data, int frames, int channelCount) {
                const int total = frames * (channelCount > 0 ? channelCount : 1);
                for (int i = 0; i < total; ++i) queue->push(data[i]);
            },
            deviceId, sampleRate_, count);
    };

    if (!openDevice(channels)) {
        if (channels > 2 && openDevice(2)) {
            channels = 2;
        } else if (channels != 1 && openDevice(1)) {
            channels = 1;
        } else {
            recordingAudio_ = false;
            return false;
        }
    }

    const double rate = audioInput_.sampleRate();
    if (rate > 0.0) audioRecordSampleRate_ = rate;
    return true;
}

void Engine::pollAudioRecording() {
    if (!recordingAudio_ || !audioRecordQueue_) return;
    float buffer[2048];
    for (;;) {
        const int count = audioRecordQueue_->pop(buffer, 2048);
        if (count <= 0) break;
        audioRecordData_.insert(audioRecordData_.end(), buffer, buffer + count);
    }

    const int channels = std::max(1, audioRecordChannels_);
    if (static_cast<int>(audioRecordPeaks_.size()) != channels) {
        audioRecordPeaks_.assign(static_cast<std::size_t>(channels), {});
        audioRecordPartialPeak_.assign(static_cast<std::size_t>(channels), 0.0f);
    }
    const std::size_t frames = audioRecordData_.size() / static_cast<std::size_t>(channels);
    for (std::size_t frame = audioRecordPeakScanned_; frame < frames; ++frame) {
        const std::size_t base = frame * static_cast<std::size_t>(channels);
        for (int c = 0; c < channels; ++c) {
            const float value = std::fabs(audioRecordData_[base + static_cast<std::size_t>(c)]);
            if (value > audioRecordPartialPeak_[static_cast<std::size_t>(c)]) {
                audioRecordPartialPeak_[static_cast<std::size_t>(c)] = value;
            }
        }
        if (++audioRecordPartialCount_ >= kWaveformWindow) {
            for (int c = 0; c < channels; ++c) {
                audioRecordPeaks_[static_cast<std::size_t>(c)].push_back(
                    audioRecordPartialPeak_[static_cast<std::size_t>(c)]);
                audioRecordPartialPeak_[static_cast<std::size_t>(c)] = 0.0f;
            }
            audioRecordPartialCount_ = 0;
        }
    }
    audioRecordPeakScanned_ = frames;
}

const std::vector<float>& Engine::recordingPeaks(int channel) const {
    static const std::vector<float> empty;
    if (channel < 0 || channel >= static_cast<int>(audioRecordPeaks_.size())) return empty;
    return audioRecordPeaks_[static_cast<std::size_t>(channel)];
}

std::shared_ptr<const AudioClipData> Engine::finishAudioRecording() {
    if (!recordingAudio_) return nullptr;
    pollAudioRecording();
    audioInput_.stop();
    recordingAudio_ = false;

    if (audioRecordData_.empty()) return nullptr;
    auto data = std::make_shared<AudioClipData>();
    data->sampleRate = audioRecordSampleRate_;
    data->channels = audioRecordChannels_;
    data->samples = std::move(audioRecordData_);
    audioRecordData_.clear();
    audioRecordPeaks_.clear();
    audioRecordPeakScanned_ = 0;
    audioRecordPartialCount_ = 0;
    audioRecordPartialPeak_.clear();
    return data;
}

std::string Engine::storeRecordedAudio(std::shared_ptr<const AudioClipData> data) {
    if (!data) return std::string();
    const std::string key = "recording:" + std::to_string(recordAssetCounter_++);
    assets_.add(key, std::move(data));
    return key;
}

void Engine::submitMidi(const MidiEvent& event) {
    recordMidi_.push(event);
    monitorMidi_.push(event);
}

int Engine::pollMidi(MidiEvent* out, int max) {
    return recordMidi_.pop(out, max);
}

void Engine::dataCallback(ma_device* device, void* output, const void* /*input*/,
                          std::uint32_t frameCount) {
    auto* self = static_cast<Engine*>(device->pUserData);
    const int channels = static_cast<int>(device->playback.channels);
    float* out = static_cast<float*>(output);

    std::memset(out, 0, static_cast<std::size_t>(frameCount) * channels * sizeof(float));
    self->render(out, channels, static_cast<int>(frameCount));
}

void Engine::renderTrackSources(const RenderTrack& track, const std::vector<TempoChange>& tempoMap,
                                double segmentStartSeconds, int frames, float* const* scratch,
                                bool synthMidi) {
    const double segmentEndSeconds = segmentStartSeconds + frames / sampleRate_;

    for (const RenderClip& clip : track.clips) {
        if (!clip.data) continue;

        const double clipStartSeconds = timeAt(tempoMap, clip.startBeats);
        const double clipEndSeconds = timeAt(tempoMap, clip.startBeats + clip.lengthBeats);
        if (clipEndSeconds <= segmentStartSeconds || clipStartSeconds >= segmentEndSeconds) continue;

        const double clipStartFrames = (clipStartSeconds - segmentStartSeconds) * sampleRate_;
        const double clipEndFrames = (clipEndSeconds - segmentStartSeconds) * sampleRate_;

        const long long firstSample =
            static_cast<long long>(std::max(0.0, std::ceil(clipStartFrames)));
        const long long lastSample = static_cast<long long>(
            std::min(static_cast<double>(frames), std::floor(clipEndFrames)));

        const std::size_t assetFrames = clip.data->frameCount();
        const int assetChannels = clip.data->channels;
        const float gain = clip.gain;
        const double offsetFrames = clip.offsetSeconds * sampleRate_;

        // Short linear fades where the clip cuts into the audio, so trimmed
        // edges don't click. An untrimmed start keeps its attack intact.
        const double fadeFrames =
            std::min(kClipEdgeFadeSeconds * sampleRate_, (clipEndFrames - clipStartFrames) * 0.5);
        const bool fadeIn = clip.offsetSeconds > 1e-9;

        for (long long i = firstSample; i < lastSample; ++i) {
            const long long assetFrame =
                static_cast<long long>(std::floor(static_cast<double>(i) - clipStartFrames +
                                                  offsetFrames));
            if (assetFrame < 0 || static_cast<std::size_t>(assetFrame) >= assetFrames) continue;

            float envelope = gain;
            if (fadeFrames > 0.0) {
                const double fromStart = static_cast<double>(i) - clipStartFrames;
                const double toEnd = clipEndFrames - static_cast<double>(i);
                double ramp = 1.0;
                if (fadeIn && fromStart < fadeFrames) ramp = fromStart / fadeFrames;
                if (toEnd < fadeFrames) ramp = std::min(ramp, toEnd / fadeFrames);
                envelope = static_cast<float>(gain * std::max(0.0, ramp));
            }

            const float* src =
                &clip.data->samples[static_cast<std::size_t>(assetFrame) * assetChannels];
            scratch[0][i] += src[0] * envelope;
            scratch[1][i] += (assetChannels > 1 ? src[1] : src[0]) * envelope;
        }
    }

    if (!synthMidi) return;

    for (const RenderMidiNote& note : track.notes) {
        const double frequency = midiFrequency(note.pitch);
        const double noteStartSeconds = timeAt(tempoMap, note.startBeats);
        const double noteEndSeconds = timeAt(tempoMap, note.startBeats + note.lengthBeats);
        if (noteEndSeconds <= segmentStartSeconds || noteStartSeconds >= segmentEndSeconds) continue;

        const double noteStartFrames = (noteStartSeconds - segmentStartSeconds) * sampleRate_;
        const double noteEndFrames = (noteEndSeconds - segmentStartSeconds) * sampleRate_;

        const long long first =
            static_cast<long long>(std::max(0.0, std::ceil(noteStartFrames)));
        const long long last = static_cast<long long>(
            std::min(static_cast<double>(frames), std::floor(noteEndFrames)));
        const double noteFrames = noteEndFrames - noteStartFrames;
        const double fadeFrames = std::min(0.005 * sampleRate_, noteFrames * 0.5);
        const float gain = 0.3f * note.velocity;

        for (long long i = first; i < last; ++i) {
            const double pos = static_cast<double>(i) - noteStartFrames;
            double envelope = 1.0;
            if (fadeFrames > 0.0) {
                if (pos < fadeFrames) {
                    envelope = pos / fadeFrames;
                } else if (noteFrames - pos < fadeFrames) {
                    envelope = (noteFrames - pos) / fadeFrames;
                }
            }
            const float sample = static_cast<float>(
                gain * envelope * std::sin(kTwoPi * frequency * pos / sampleRate_));
            scratch[0][i] += sample;
            scratch[1][i] += sample;
        }
    }
}

void Engine::renderInstrumentMidi(const RenderTrack& track, const std::vector<TempoChange>& tempoMap,
                                  double segmentStartSeconds, int frames,
                                  const ProcessContext& ctx) {
    if (!track.instrument || !track.instrument->acceptsMidi()) return;

    constexpr int kMaxEvents = 512;
    MidiEvent events[kMaxEvents];
    int count = 0;
    const double segmentEndSeconds = segmentStartSeconds + frames / sampleRate_;

    // Pitch-bend automation is emitted at a fixed control rate so ramps stay
    // smooth while still capping the event count per block. While this track is
    // being recorded, its timeline automation is muted so the live wheel wins.
    const bool recordingThisTrack =
        track.id == recordingTrack_.load(std::memory_order_relaxed);
    if (!track.pitchAutomation.empty() && !recordingThisTrack) {
        constexpr int kBendStep = 64;
        for (int offset = 0; offset < frames && count + 1 < kMaxEvents; offset += kBendStep) {
            const double seconds = segmentStartSeconds + offset / sampleRate_;
            const double beat = beatsAtTime(tempoMap, seconds);
            const float value = evaluateAutomation(track.pitchAutomation, beat, 0.0f);
            const int bend = static_cast<int>(std::lround((value * 0.5 + 0.5) * 16383.0));
            MidiEvent e;
            e.type = MidiEvent::Type::PitchBend;
            e.value = std::clamp(bend, 0, 16383);
            e.sampleOffset = offset;
            events[count++] = e;
        }
    }

    for (const RenderMidiNote& note : track.notes) {
        if (count + 2 > kMaxEvents) break;
        const double noteStartSeconds = timeAt(tempoMap, note.startBeats);
        const double noteEndSeconds = timeAt(tempoMap, note.startBeats + note.lengthBeats);

        if (noteStartSeconds >= segmentStartSeconds && noteStartSeconds < segmentEndSeconds) {
            MidiEvent e;
            e.type = MidiEvent::Type::NoteOn;
            e.pitch = note.pitch;
            e.velocity = note.velocity;
            e.sampleOffset =
                static_cast<int>((noteStartSeconds - segmentStartSeconds) * sampleRate_);
            events[count++] = e;
        }
        if (noteEndSeconds >= segmentStartSeconds && noteEndSeconds < segmentEndSeconds) {
            MidiEvent e;
            e.type = MidiEvent::Type::NoteOff;
            e.pitch = note.pitch;
            e.velocity = 0.0f;
            e.sampleOffset = static_cast<int>((noteEndSeconds - segmentStartSeconds) * sampleRate_);
            events[count++] = e;
        }
    }

    if (count > 0) track.instrument->processMidi(ctx, events, count);
}

namespace {

// Balance-style pan: the far side is attenuated linearly and the near side is
// left alone, so a centred track is unchanged and stereo sources keep their
// image.
void panGains(float pan, float gain, float& left, float& right) {
    pan = std::clamp(pan, -1.0f, 1.0f);
    left = gain * (pan > 0.0f ? 1.0f - pan : 1.0f);
    right = gain * (pan < 0.0f ? 1.0f + pan : 1.0f);
}

float trackPan(const RenderTrack& track, double beat) {
    const float pan = track.pan.load(std::memory_order_relaxed);
    if (track.panAutomation.empty()) return pan;
    return evaluateAutomation(track.panAutomation, beat, pan);
}

void applyPluginAutomation(const RenderTrack& track, double beat) {
    for (const RenderPluginAutomation& lane : track.pluginAutomation) {
        const float value = evaluateAutomation(lane.clips, beat, -1.0f);
        if (value < 0.0f || value == lane.lastSent) continue;
        lane.lastSent = value;
        lane.node->setParameter(lane.pluginParamId, std::clamp(value, 0.0f, 1.0f));
    }
}

} // namespace

void Engine::processTrack(const RenderPlan& plan, std::size_t index,
                          const std::vector<TempoChange>& tempoMap, double segmentStartSeconds,
                          int count, const ProcessContext& ctx, bool renderTimeline,
                          bool injectLiveMidi, bool compensate) {
    if (index >= plan.tracks.size() || index >= plan.buses.size()) return;

    RenderTrack& track = *plan.tracks[index];
    float* bus = plan.buses[index].data();
    float* scratch[kScratchChannels] = {scratch_[0].data(), scratch_[1].data()};

    std::memset(scratch[0], 0, sizeof(float) * static_cast<std::size_t>(count));
    std::memset(scratch[1], 0, sizeof(float) * static_cast<std::size_t>(count));

    // Read-ahead: this track's timeline, plugin context and plugin automation
    // run `readAheadFrames` early so its output lands on the transport; its
    // fader runs only as far ahead as the latency after it.
    ProcessContext trackCtx = ctx;
    double readSeconds = segmentStartSeconds;
    double faderBeat = ctx.positionBeats;
    if (compensate && renderTimeline) {
        if (track.readAheadFrames > 0) {
            readSeconds += track.readAheadFrames / sampleRate_;
            trackCtx.positionBeats = beatsAtSeconds(tempoMap, readSeconds);
            trackCtx.tempo = tempoAt(tempoMap, std::max(0.0, trackCtx.positionBeats));
            trackCtx.samplePosition += track.readAheadFrames;
            fillMusicalTime(trackCtx, &plan);
        }
        if (track.downstreamFrames > 0) {
            faderBeat = beatsAtSeconds(tempoMap,
                                       segmentStartSeconds + track.downstreamFrames / sampleRate_);
        }
    }

    applyPluginAutomation(track, trackCtx.positionBeats);

    if (track.instrument) {
        if (injectLiveMidi && liveMidiCount_ > 0 &&
            track.id == armedTrack_.load(std::memory_order_acquire)) {
            track.instrument->processMidi(trackCtx, liveMidi_, liveMidiCount_);
        }
        if (renderTimeline) {
            renderInstrumentMidi(track, tempoMap, readSeconds, count, trackCtx);
        }
        track.instrument->process(trackCtx, scratch, kScratchChannels, count);
    }

    if (renderTimeline) {
        renderTrackSources(track, tempoMap, readSeconds, count, scratch,
                           track.instrument == nullptr && !track.instrumentBypassed);
    }

    // Solo mutes a track's own generators without blocking audio routed in from
    // upstream, so a bus carrying a soloed child keeps passing it.
    if (!track.sourceGate.load(std::memory_order_relaxed)) {
        std::memset(scratch[0], 0, sizeof(float) * static_cast<std::size_t>(count));
        std::memset(scratch[1], 0, sizeof(float) * static_cast<std::size_t>(count));
    }

    // The bus already holds output routed in from upstream tracks; sum this
    // track's own sources on top so the insert chain processes the full signal.
    for (int i = 0; i < count; ++i) {
        bus[i] += scratch[0][i];
        bus[kScratchFrames + i] += scratch[1][i];
    }

    float* busChannels[kScratchChannels] = {bus, bus + kScratchFrames};
    for (AudioNode* insert : track.inserts) {
        if (insert) insert->process(trackCtx, busChannels, kScratchChannels, count);
    }

    float baseGain = track.gain.load(std::memory_order_relaxed);
    if (!track.gainAutomation.empty()) {
        baseGain = evaluateAutomation(track.gainAutomation, faderBeat, baseGain);
    }
    const float gain = track.outputGate.load(std::memory_order_relaxed) ? baseGain : 0.0f;
    float* dstL;
    float* dstR;
    if (track.outputIndex >= 0 && static_cast<std::size_t>(track.outputIndex) < plan.buses.size()) {
        float* dst = plan.buses[static_cast<std::size_t>(track.outputIndex)].data();
        dstL = dst;
        dstR = dst + kScratchFrames;
    } else {
        dstL = masterScratch_[0].data();
        dstR = masterScratch_[1].data();
    }
    float gainL = gain;
    float gainR = gain;
    panGains(trackPan(track, faderBeat), gain, gainL, gainR);
    for (int i = 0; i < count; ++i) {
        dstL[i] += bus[i] * gainL;
        dstR[i] += bus[kScratchFrames + i] * gainR;
    }
}

void Engine::renderIdle(float* interleaved, int channels, int frames) {
    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    if (!plan) return;

    const std::vector<TempoChange>& tempoMap = plan->tempoMap;
    const double tempo = tempoAt(tempoMap, project_.transport().positionBeats.load());
    const double positionBeats = project_.transport().positionBeats.load();
    const double framesPerBeat = tempo > 0.0 ? sampleRate_ * 60.0 / tempo : 0.0;
    const double blockStartFrame = positionBeats * framesPerBeat;

    for (int base = 0; base < frames; base += kScratchFrames) {
        const int count = std::min(kScratchFrames, frames - base);

        std::memset(masterScratch_[0].data(), 0, sizeof(float) * static_cast<std::size_t>(count));
        std::memset(masterScratch_[1].data(), 0, sizeof(float) * static_cast<std::size_t>(count));
        for (auto& bus : plan->buses) {
            std::memset(bus.data(), 0, sizeof(float) * static_cast<std::size_t>(count));
            std::memset(bus.data() + kScratchFrames, 0,
                        sizeof(float) * static_cast<std::size_t>(count));
        }

        ProcessContext ctx;
        ctx.sampleRate = sampleRate_;
        ctx.blockSize = count;
        ctx.positionBeats = positionBeats;
        ctx.beatsPerBlock = framesPerBeat > 0.0 ? count / framesPerBeat : 0.0;
        ctx.tempo = tempo;
        ctx.samplePosition = blockStartFrame + base;
        ctx.playing = false;
        fillMusicalTime(ctx, plan);

        // Instruments stay live while stopped; timeline clips are not played.
        for (std::size_t index : plan->order) {
            processTrack(*plan, index, tempoMap, 0.0, count, ctx, /*renderTimeline=*/false,
                         /*injectLiveMidi=*/base == 0);
        }

        applyMaster(plan, interleaved + static_cast<std::size_t>(base) * channels, channels,
                    count, ctx);
    }
}

void Engine::applyMaster(const RenderPlan* plan, float* interleaved, int channels, int count,
                         const ProcessContext& ctx, bool compensate) {
    float* bus[kScratchChannels] = {masterScratch_[0].data(), masterScratch_[1].data()};

    if (plan && plan->master) {
        // The master's inserts receive audio for (transport + their latency);
        // its fader is on the transport.
        ProcessContext insertCtx = ctx;
        const int ahead = plan->master->readAheadFrames;
        if (compensate && ahead > 0) {
            const double seconds = timeAt(plan->tempoMap, ctx.positionBeats) + ahead / sampleRate_;
            insertCtx.positionBeats = beatsAtSeconds(plan->tempoMap, seconds);
            insertCtx.tempo = tempoAt(plan->tempoMap, std::max(0.0, insertCtx.positionBeats));
            insertCtx.samplePosition += ahead;
            fillMusicalTime(insertCtx, plan);
        }
        applyPluginAutomation(*plan->master, insertCtx.positionBeats);
        for (AudioNode* insert : plan->master->inserts) {
            if (insert) insert->process(insertCtx, bus, kScratchChannels, count);
        }
        float gain = plan->master->gain.load(std::memory_order_relaxed);
        if (!plan->master->gainAutomation.empty()) {
            gain = evaluateAutomation(plan->master->gainAutomation, ctx.positionBeats, gain);
        }
        if (plan->master->mute.load(std::memory_order_relaxed)) gain = 0.0f;
        float gainL = gain;
        float gainR = gain;
        panGains(trackPan(*plan->master, ctx.positionBeats), gain, gainL, gainR);
        for (int i = 0; i < count; ++i) {
            interleaved[i * channels] += bus[0][i] * gainL;
            if (channels > 1) {
                interleaved[i * channels + 1] += bus[1][i] * gainR;
            }
        }
        return;
    }

    for (int i = 0; i < count; ++i) {
        interleaved[i * channels] += bus[0][i];
        if (channels > 1) {
            interleaved[i * channels + 1] += bus[1][i];
        }
    }
}

void Engine::flushNotesOff(float* interleaved, int channels, int frames) {
    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    if (!plan || frames <= 0) return;

    const int count = std::min(frames, kScratchFrames);
    const double tempo = tempoAt(plan->tempoMap, project_.transport().positionBeats.load());

    std::memset(masterScratch_[0].data(), 0, sizeof(float) * static_cast<std::size_t>(count));
    std::memset(masterScratch_[1].data(), 0, sizeof(float) * static_cast<std::size_t>(count));
    for (auto& bus : plan->buses) {
        std::memset(bus.data(), 0, sizeof(float) * static_cast<std::size_t>(count));
        std::memset(bus.data() + kScratchFrames, 0,
                    sizeof(float) * static_cast<std::size_t>(count));
    }

    ProcessContext ctx;
    ctx.sampleRate = sampleRate_;
    ctx.blockSize = count;
    ctx.tempo = tempo;
    ctx.playing = false;

    for (const auto& track : plan->tracks) {
        if (track->instrument) track->instrument->allNotesOff();
    }
    // Let the release tails flow through the same routing/inserts.
    for (std::size_t index : plan->order) {
        processTrack(*plan, index, plan->tempoMap, 0.0, count, ctx, /*renderTimeline=*/false,
                     /*injectLiveMidi=*/false);
    }

    applyMaster(plan, interleaved, channels, count, ctx);
}

// `seconds` is the transport time; with compensation each track's timeline
// was read `readAheadFrames` ahead of it, so that is where its notes sound.
void Engine::releaseNotesSustainingAt(const RenderPlan& plan,
                                      const std::vector<TempoChange>& tempoMap, double seconds,
                                      bool compensate) {
    for (const auto& track : plan.tracks) {
        if (!track->instrument || track->notes.empty()) continue;

        const double readSeconds =
            seconds + (compensate ? track->readAheadFrames / sampleRate_ : 0.0);
        MidiEvent offs[256];
        int count = 0;
        for (const RenderMidiNote& note : track->notes) {
            if (count >= 256) break;
            const double noteStart = timeAt(tempoMap, note.startBeats);
            const double noteEnd = timeAt(tempoMap, note.startBeats + note.lengthBeats);
            if (noteStart < readSeconds && noteEnd > readSeconds) {
                MidiEvent e;
                e.type = MidiEvent::Type::NoteOff;
                e.pitch = note.pitch;
                e.velocity = 0.0f;
                offs[count++] = e;
            }
        }
        if (count > 0) track->instrument->processMidi(ProcessContext{}, offs, count);
    }
}

void Engine::queueNoteOffsForRemovedNotes(const RenderPlan& previous, const RenderPlan& next) {
    const double now = project_.transport().positionBeats.load(std::memory_order_relaxed);
    for (const auto& oldTrack : previous.tracks) {
        AudioNode* node = oldTrack->instrument;
        if (!node) continue;

        const RenderTrack* newTrack = nullptr;
        for (const auto& candidate : next.tracks) {
            if (candidate->id == oldTrack->id) {
                newTrack = candidate.get();
                break;
            }
        }

        // With read-ahead the instrument is ahead of the transport.
        double trackNow = now;
        if (oldTrack->readAheadFrames > 0) {
            trackNow = beatsAtSeconds(previous.tempoMap, timeAt(previous.tempoMap, now) +
                                                            oldTrack->readAheadFrames / sampleRate_);
        }
        for (const RenderMidiNote& note : oldTrack->notes) {
            const double noteEnd = note.startBeats + note.lengthBeats;
            if (note.startBeats > trackNow || now >= noteEnd) continue; // not sounding now

            // A matching note on the same instrument is still sounding, so leave
            // it alone; a moved/reassigned note no longer maps to this voice.
            bool stillSounding = false;
            if (newTrack && newTrack->instrument == node) {
                for (const RenderMidiNote& n : newTrack->notes) {
                    if (n.pitch == note.pitch &&
                        std::fabs(n.startBeats - note.startBeats) < 1e-6 &&
                        std::fabs(n.lengthBeats - note.lengthBeats) < 1e-6) {
                        stillSounding = true;
                        break;
                    }
                }
            }
            if (stillSounding) continue;

            pendingNoteOffs_.push(QueuedNoteOff{node, note.pitch});
        }
    }
}

void Engine::buildMetronomeClicks() {
    const int length = std::max(1, static_cast<int>(sampleRate_ * 0.045));
    auto fill = [&](std::vector<float>& buffer, double frequency, float gain) {
        buffer.resize(static_cast<std::size_t>(length));
        for (int i = 0; i < length; ++i) {
            const double t = static_cast<double>(i) / sampleRate_;
            const double envelope = std::exp(-t * 70.0);
            buffer[static_cast<std::size_t>(i)] =
                static_cast<float>(std::sin(kTwoPi * frequency * t) * envelope * gain);
        }
    };
    fill(metroAccent_, 1568.0, 0.6f);
    fill(metroTick_, 988.0, 0.42f);
}

void Engine::fillMusicalTime(ProcessContext& ctx, const RenderPlan* plan) const {
    static const std::vector<TimeSignature> kDefaultSigs{{0.0, 4, 4}};
    const std::vector<TimeSignature>& sigs =
        (plan && !plan->timeSignatures.empty()) ? plan->timeSignatures : kDefaultSigs;

    const double beat = ctx.positionBeats;
    int bars = 0;
    for (std::size_t i = 0; i < sigs.size(); ++i) {
        const TimeSignature& ts = sigs[i];
        const double barLength = std::max(1e-6, ts.numerator * 4.0 / ts.denominator);
        const bool last = i + 1 == sigs.size() || sigs[i + 1].positionBeats > beat + 1e-9;
        if (last) {
            const double barsIn = std::floor((beat - ts.positionBeats) / barLength + 1e-9);
            ctx.timeSigNumerator = ts.numerator;
            ctx.timeSigDenominator = ts.denominator;
            ctx.barStartBeats = ts.positionBeats + barsIn * barLength;
            ctx.barNumber = bars + static_cast<int>(barsIn);
            break;
        }
        bars += static_cast<int>(
            std::ceil((sigs[i + 1].positionBeats - ts.positionBeats) / barLength - 1e-9));
    }

    const Transport& transport = project_.transport();
    const double loopStart = transport.loopStartBeats.load(std::memory_order_relaxed);
    const double loopEnd = transport.loopEndBeats.load(std::memory_order_relaxed);
    ctx.looping = transport.loopEnabled.load(std::memory_order_relaxed) && loopEnd > loopStart;
    ctx.loopStartBeats = loopStart;
    ctx.loopEndBeats = loopEnd;
}

void Engine::resetMetronomeSchedule(double beat) {
    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    static const std::vector<TimeSignature> kDefaultSigs{{0.0, 4, 4}};
    const std::vector<TimeSignature>& sigs =
        (plan && !plan->timeSignatures.empty()) ? plan->timeSignatures : kDefaultSigs;

    // Negative beats are valid during the recording count-in pre-roll; the
    // first signature governs the grid before the first change.
    const TimeSignature& ts = signatureAt(sigs, beat);
    const double beatUnit = 4.0 / static_cast<double>(ts.denominator);
    const double relative = beat - ts.positionBeats;
    const double index = std::ceil(relative / beatUnit - 1e-9);
    metroNextBeat_ = ts.positionBeats + index * beatUnit;
    metroScheduleSet_ = true;
    metroSample_ = 0;
    metroClick_ = nullptr;
}

void Engine::renderMetronome(float* interleaved, int channels, int frames, double beatAtStart,
                             double framesPerBeat) {
    if (framesPerBeat <= 0.0) return;
    if (!project_.transport().metronome.load(std::memory_order_relaxed)) return;

    // The grid is not advanced while the metronome is off, so resync if it fell
    // behind (e.g. it was just re-enabled) to avoid firing a burst of catch-up.
    if (metroNextBeat_ < beatAtStart - 1e-6) resetMetronomeSchedule(beatAtStart);

    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    static const std::vector<TimeSignature> kDefaultSigs{{0.0, 4, 4}};
    const std::vector<TimeSignature>& sigs =
        (plan && !plan->timeSignatures.empty()) ? plan->timeSignatures : kDefaultSigs;

    for (int i = 0; i < frames; ++i) {
        const double current = beatAtStart + (static_cast<double>(i) + 1.0) / framesPerBeat;
        if (metroNextBeat_ <= current + 1e-9) {
            const TimeSignature& ts = signatureAt(sigs, metroNextBeat_);
            const double beatUnit = 4.0 / static_cast<double>(ts.denominator);
            const int index = static_cast<int>(
                std::llround((metroNextBeat_ - ts.positionBeats) / beatUnit));
            metroClick_ = (index % ts.numerator == 0) ? &metroAccent_ : &metroTick_;
            metroSample_ = 0;

            // Snap the following pulse to the grid of whichever signature applies there.
            const double next = metroNextBeat_ + beatUnit;
            const TimeSignature& nextTs = signatureAt(sigs, next);
            const double nextUnit = 4.0 / static_cast<double>(nextTs.denominator);
            const double relative = next - nextTs.positionBeats;
            metroNextBeat_ = nextTs.positionBeats + std::ceil(relative / nextUnit - 1e-9) * nextUnit;
        }

        if (metroClick_ && metroSample_ < static_cast<int>(metroClick_->size())) {
            const float sample = (*metroClick_)[static_cast<std::size_t>(metroSample_++)];
            interleaved[i * channels] += sample;
            if (channels > 1) interleaved[i * channels + 1] += sample;
        }
    }
}

void Engine::render(float* interleaved, int channels, int frames) {
    audioBlocks_.fetch_add(1, std::memory_order_release);
    liveMidiCount_ = monitorMidi_.pop(liveMidi_, 64);
    liveMidiCount_ += localMidi_.pop(liveMidi_ + liveMidiCount_, 64 - liveMidiCount_);

    // Note-offs queued by control-thread plan edits (e.g. deleting a clip while
    // playing) so removed notes stop immediately instead of hanging.
    QueuedNoteOff queuedOffs[64];
    const int queuedCount = pendingNoteOffs_.pop(queuedOffs, 64);
    for (int i = 0; i < queuedCount; ++i) {
        MidiEvent e;
        e.type = MidiEvent::Type::NoteOff;
        e.pitch = queuedOffs[i].pitch;
        e.velocity = 0.0f;
        queuedOffs[i].node->processMidi(ProcessContext{}, &e, 1);
    }

    Transport& transport = project_.transport();
    if (!transport.playing.load()) {
        metroScheduleSet_ = false;
        metroSample_ = 0;
        metroClick_ = nullptr;
        if (wasPlaying_) {
            wasPlaying_ = false;
            flushNotesOff(interleaved, channels, frames);
            return;
        }
        // Instruments stay live while stopped so plugin editors and on-screen
        // keyboards produce sound; timeline notes/clips are not played.
        renderIdle(interleaved, channels, frames);
        return;
    }
    const bool starting = !wasPlaying_;
    wasPlaying_ = true;

    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    static const std::vector<TempoChange> kDefaultTempo{{0.0, 120.0}};
    const std::vector<TempoChange>& tempoMap = plan ? plan->tempoMap : kDefaultTempo;

    double beats = transport.positionBeats.load();
    double seconds = timeAt(tempoMap, beats);

    // Loop region (control-thread atomics). Only active when it has length.
    const double loopStart = transport.loopStartBeats.load(std::memory_order_relaxed);
    const double loopEnd = transport.loopEndBeats.load(std::memory_order_relaxed);
    const bool looping =
        transport.loopEnabled.load(std::memory_order_relaxed) && loopEnd - loopStart > 1e-6;
    const double loopEndSeconds = looping ? timeAt(tempoMap, loopEnd) : 0.0;
    // Read-ahead does not handle the loop seam yet, so compensation is off
    // while looping.
    const bool compensate = !looping;
    if (starting) {
        prerollRemaining_ = (plan && compensate) ? plan->maxReadAhead : 0;
        lastPreroll_.store(prerollRemaining_, std::memory_order_relaxed);
    }

    const bool seeked = !starting && std::fabs(beats - lastRenderEndBeat_) > 1e-3;
    // Timeline notes sounding where playback left off would otherwise hang
    // until their note-off at the old position comes round again.
    if (seeked && plan) {
        releaseNotesSustainingAt(*plan, tempoMap, timeAt(tempoMap, lastRenderEndBeat_),
                                 lastRenderCompensated_);
    }
    // (Re)start the metronome grid after play or a seek while playing.
    if (!metroScheduleSet_ || seeked) {
        resetMetronomeSchedule(beats);
    }

    for (int base = 0; base < frames;) {
        const double tempo = tempoAt(tempoMap, beats);
        if (tempo <= 0.0) break;
        const double framesPerBeat = sampleRate_ * 60.0 / tempo;

        // Pre-roll: hold the transport at the start while each track renders
        // the stretch just before it (ending at start + its read-ahead), so
        // nothing near the start is skipped. Output is discarded.
        if (prerollRemaining_ > 0 && plan) {
            const int count = std::min({kScratchFrames, frames - base, prerollRemaining_});
            const double virtualSeconds = seconds - prerollRemaining_ / sampleRate_;
            std::memset(masterScratch_[0].data(), 0,
                        sizeof(float) * static_cast<std::size_t>(count));
            std::memset(masterScratch_[1].data(), 0,
                        sizeof(float) * static_cast<std::size_t>(count));
            for (auto& bus : plan->buses) {
                std::memset(bus.data(), 0, sizeof(float) * static_cast<std::size_t>(count));
                std::memset(bus.data() + kScratchFrames, 0,
                            sizeof(float) * static_cast<std::size_t>(count));
            }
            ProcessContext ctx;
            ctx.sampleRate = sampleRate_;
            ctx.blockSize = count;
            ctx.positionBeats = beatsAtSeconds(tempoMap, virtualSeconds);
            ctx.beatsPerBlock = count / framesPerBeat;
            ctx.tempo = tempo;
            ctx.samplePosition = virtualSeconds * sampleRate_;
            ctx.playing = true;
            fillMusicalTime(ctx, plan);
            for (std::size_t index : plan->order) {
                processTrack(*plan, index, tempoMap, virtualSeconds, count, ctx,
                             /*renderTimeline=*/true, /*injectLiveMidi=*/base == 0,
                             /*compensate=*/true);
            }
            float* out = interleaved + static_cast<std::size_t>(base) * channels;
            applyMaster(plan, out, channels, count, ctx, /*compensate=*/true);
            std::memset(out, 0, sizeof(float) * static_cast<std::size_t>(count) * channels);
            prerollRemaining_ -= count;
            base += count;
            continue;
        }

        int count = std::min(kScratchFrames, frames - base);
        // Keep each sub-block inside a single tempo region so the beat<->frame
        // mapping stays linear across it.
        const double nextChange = nextTempoChangeAt(tempoMap, beats);
        if (nextChange < std::numeric_limits<double>::infinity()) {
            const double framesToChange = (nextChange - beats) * framesPerBeat;
            if (framesToChange < static_cast<double>(count)) {
                count = std::max(1, static_cast<int>(std::ceil(framesToChange)));
            }
        }
        // Likewise keep the sub-block inside the loop so we can wrap exactly at
        // the loop end instead of overshooting it.
        if (looping) {
            const double framesToLoopEnd = (loopEnd - beats) * framesPerBeat;
            if (framesToLoopEnd > 0.0 && framesToLoopEnd < static_cast<double>(count)) {
                count = std::max(1, static_cast<int>(std::ceil(framesToLoopEnd)));
            }
        }

        if (plan) {
            std::memset(masterScratch_[0].data(), 0,
                        sizeof(float) * static_cast<std::size_t>(count));
            std::memset(masterScratch_[1].data(), 0,
                        sizeof(float) * static_cast<std::size_t>(count));
            for (auto& bus : plan->buses) {
                std::memset(bus.data(), 0, sizeof(float) * static_cast<std::size_t>(count));
                std::memset(bus.data() + kScratchFrames, 0,
                            sizeof(float) * static_cast<std::size_t>(count));
            }

            ProcessContext ctx;
            ctx.sampleRate = sampleRate_;
            ctx.blockSize = count;
            ctx.positionBeats = beats;
            ctx.beatsPerBlock = count / framesPerBeat;
            ctx.tempo = tempo;
            ctx.samplePosition = std::max(0.0, seconds * sampleRate_);
            ctx.playing = true;
            fillMusicalTime(ctx, plan);

            for (std::size_t index : plan->order) {
                processTrack(*plan, index, tempoMap, seconds, count, ctx, /*renderTimeline=*/true,
                             /*injectLiveMidi=*/base == 0, compensate);
            }

            ProcessContext masterCtx;
            masterCtx.sampleRate = sampleRate_;
            masterCtx.blockSize = count;
            masterCtx.positionBeats = beats;
            masterCtx.beatsPerBlock = count / framesPerBeat;
            masterCtx.tempo = tempo;
            masterCtx.samplePosition = std::max(0.0, seconds * sampleRate_);
            masterCtx.playing = true;
            fillMusicalTime(masterCtx, plan);
            applyMaster(plan, interleaved + static_cast<std::size_t>(base) * channels, channels,
                        count, masterCtx, compensate);
        }

        renderMetronome(interleaved + static_cast<std::size_t>(base) * channels, channels, count,
                        beats, framesPerBeat);

        base += count;
        beats += count / framesPerBeat;
        seconds += count / sampleRate_;

        if (looping && beats >= loopEnd - 1e-9) {
            // Release notes that sustain across the seam so they do not hang when
            // playback jumps back; any that re-enter the loop are retriggered.
            if (plan) {
                releaseNotesSustainingAt(*plan, tempoMap, loopEndSeconds,
                                         /*compensate=*/false);
            }
            beats = loopStart + std::fmod(beats - loopEnd, loopEnd - loopStart);
            seconds = timeAt(tempoMap, beats);
            resetMetronomeSchedule(beats);
        }
    }

    lastRenderEndBeat_ = beats;
    lastRenderCompensated_ = compensate;
    transport.positionBeats.store(beats);
}

bool Engine::beginRenderSong(double endBeats, const AudioSink& sink) {
    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    if (!plan || endBeats <= 0.0) return false;

    for (const auto& track : plan->tracks) {
        if (track->instrument) track->instrument->allNotesOff();
    }

    const double endSeconds = timeAt(plan->tempoMap, endBeats);
    const double totalFrames = std::floor(endSeconds * sampleRate_ + 0.5);
    if (totalFrames <= 0.0) return false;

    offlinePlan_ = plan;
    offlineTotalFrames_ = totalFrames;
    offlineRenderedFrames_ = 0.0;
    offlineBeats_ = 0.0;
    offlineSeconds_ = 0.0;
    offlinePreroll_ = plan->maxReadAhead;
    offlineSink_ = sink;
    const std::size_t blockSamples =
        static_cast<std::size_t>(kScratchFrames) * kScratchChannels;
    if (offlineBlock_.size() < blockSamples) offlineBlock_.assign(blockSamples, 0.0f);
    offlineActive_ = true;
    return true;
}

bool Engine::renderSongChunk(long long maxFrames) {
    if (!offlineActive_ || !offlinePlan_) return true;
    const RenderPlan& plan = *offlinePlan_;
    const std::vector<TempoChange>& tempoMap = plan.tempoMap;

    long long budget = maxFrames;

    // Same pre-roll as live playback, so the file starts exactly on beat 0.
    while (budget > 0 && offlinePreroll_ > 0) {
        const int n = static_cast<int>(
            std::min<long long>({kScratchFrames, offlinePreroll_, budget}));
        const double virtualSeconds = offlineSeconds_ - offlinePreroll_ / sampleRate_;
        const double tempo = tempoAt(tempoMap, 0.0);
        std::memset(masterScratch_[0].data(), 0, sizeof(float) * static_cast<std::size_t>(n));
        std::memset(masterScratch_[1].data(), 0, sizeof(float) * static_cast<std::size_t>(n));
        std::memset(offlineBlock_.data(), 0,
                    sizeof(float) * static_cast<std::size_t>(n) * kScratchChannels);
        for (auto& bus : plan.buses) {
            std::memset(bus.data(), 0, sizeof(float) * static_cast<std::size_t>(n));
            std::memset(bus.data() + kScratchFrames, 0,
                        sizeof(float) * static_cast<std::size_t>(n));
        }
        ProcessContext ctx;
        ctx.sampleRate = sampleRate_;
        ctx.blockSize = n;
        ctx.positionBeats = beatsAtSeconds(tempoMap, virtualSeconds);
        ctx.beatsPerBlock = tempo > 0.0 ? n * tempo / (60.0 * sampleRate_) : 0.0;
        ctx.tempo = tempo;
        ctx.samplePosition = virtualSeconds * sampleRate_;
        ctx.playing = true;
        fillMusicalTime(ctx, &plan);
        for (std::size_t index : plan.order) {
            processTrack(plan, index, tempoMap, virtualSeconds, n, ctx, /*renderTimeline=*/true,
                         /*injectLiveMidi=*/false, /*compensate=*/true);
        }
        applyMaster(&plan, offlineBlock_.data(), kScratchChannels, n, ctx, /*compensate=*/true);
        offlinePreroll_ -= n;
        budget -= n;
    }

    while (budget > 0 && offlineRenderedFrames_ < offlineTotalFrames_) {
        const double tempo = tempoAt(tempoMap, offlineBeats_);
        if (tempo <= 0.0) {
            // Give up on an invalid tempo map rather than spinning forever.
            offlineRenderedFrames_ = offlineTotalFrames_;
            break;
        }
        const double framesPerBeat = sampleRate_ * 60.0 / tempo;

        long long count = std::min<long long>(
            kScratchFrames,
            static_cast<long long>(offlineTotalFrames_ - offlineRenderedFrames_));
        count = std::min(count, budget);
        // Keep each sub-block inside a single tempo region so the beat<->frame
        // mapping stays linear across it.
        const double nextChange = nextTempoChangeAt(tempoMap, offlineBeats_);
        if (nextChange < std::numeric_limits<double>::infinity()) {
            const double framesToChange = (nextChange - offlineBeats_) * framesPerBeat;
            if (framesToChange < static_cast<double>(count)) {
                count = std::max<long long>(1, static_cast<long long>(std::ceil(framesToChange)));
            }
        }
        const int n = static_cast<int>(count);

        std::memset(masterScratch_[0].data(), 0, sizeof(float) * static_cast<std::size_t>(n));
        std::memset(masterScratch_[1].data(), 0, sizeof(float) * static_cast<std::size_t>(n));
        std::memset(offlineBlock_.data(), 0,
                    sizeof(float) * static_cast<std::size_t>(n) * kScratchChannels);
        for (auto& bus : plan.buses) {
            std::memset(bus.data(), 0, sizeof(float) * static_cast<std::size_t>(n));
            std::memset(bus.data() + kScratchFrames, 0,
                        sizeof(float) * static_cast<std::size_t>(n));
        }

        ProcessContext ctx;
        ctx.sampleRate = sampleRate_;
        ctx.blockSize = n;
        ctx.positionBeats = offlineBeats_;
        ctx.beatsPerBlock = n / framesPerBeat;
        ctx.tempo = tempo;
        ctx.samplePosition = offlineSeconds_ * sampleRate_;
        ctx.playing = true;
        fillMusicalTime(ctx, &plan);

        for (std::size_t index : plan.order) {
            processTrack(plan, index, tempoMap, offlineSeconds_, n, ctx, /*renderTimeline=*/true,
                         /*injectLiveMidi=*/false, /*compensate=*/true);
        }

        applyMaster(&plan, offlineBlock_.data(), kScratchChannels, n, ctx, /*compensate=*/true);

        if (offlineSink_) offlineSink_(offlineBlock_.data(), n);

        offlineRenderedFrames_ += n;
        budget -= n;
        offlineBeats_ += n / framesPerBeat;
        offlineSeconds_ += n / sampleRate_;
    }

    return offlineRenderedFrames_ >= offlineTotalFrames_;
}

void Engine::endRenderSong() {
    offlineActive_ = false;
    offlinePlan_ = nullptr;
    offlineSink_ = nullptr;
}

float Engine::renderSongProgress() const {
    if (!offlineActive_ || offlineTotalFrames_ <= 0.0) return 0.0f;
    return static_cast<float>(
        std::clamp(offlineRenderedFrames_ / offlineTotalFrames_, 0.0, 1.0));
}

bool Engine::renderSong(double endBeats, const AudioSink& sink) {
    if (!beginRenderSong(endBeats, sink)) return false;
    while (!renderSongChunk(std::numeric_limits<long long>::max())) {
    }
    endRenderSong();
    return true;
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
    next->tempoMap = project.tempoChanges();
    next->timeSignatures = project.timeSignatures();

    // Instances outlive removal: old plans may still reference them for a callback.
    auto ensureInstance = [&](const PluginSlot& slot, bool isInstrument) -> AudioNode* {
        auto it = pluginInstances_.find(slot.id);
        if (it == pluginInstances_.end()) {
            PluginInfo info;
            info.id = slot.pluginId;
            info.name = slot.name;
            info.path = slot.path;
            info.uid = slot.uid;
            info.isInstrument = isInstrument;
            for (PluginHost* host : pluginHosts_) {
                auto instance = host->createInstance(info, sampleRate_, kScratchFrames);
                if (instance) {
                    it = pluginInstances_.emplace(slot.id, std::move(instance)).first;
                    if (!slot.state.empty()) it->second->setState(slot.state);
                    break;
                }
            }
        }
        return it != pluginInstances_.end() ? it->second.get() : nullptr;
    };

    // Lanes on non-volume Params that a plugin slot binds become per-parameter
    // render lanes. Call after the track's instances have been ensured.
    auto bakePluginAutomation = [&](const Track& track, RenderTrack& render) {
        for (const AutomationClip& lane : track.automation) {
            if (lane.target != AutomationTarget::Param || lane.points.empty()) continue;
            if (lane.param == track.volumeParam || lane.param == track.panParam) continue;
            std::uint32_t pluginParamId = 0;
            const PluginSlot* slot = findPluginParamOwner(track, lane.param, &pluginParamId);
            if (!slot) continue;
            auto instance = pluginInstances_.find(slot->id);
            if (instance == pluginInstances_.end()) continue;
            AudioNode* node = instance->second.get();
            RenderPluginAutomation* entry = nullptr;
            for (RenderPluginAutomation& existing : render.pluginAutomation) {
                if (existing.node == node && existing.pluginParamId == pluginParamId) {
                    entry = &existing;
                    break;
                }
            }
            if (!entry) {
                render.pluginAutomation.emplace_back();
                entry = &render.pluginAutomation.back();
                entry->node = node;
                entry->pluginParamId = pluginParamId;
            }
            entry->clips.push_back(lane);
        }
    };

    for (const Track& track : project.tracks()) {
        auto renderTrack = std::make_unique<RenderTrack>();
        renderTrack->id = track.id;
        renderTrack->clips.reserve(track.clips.size());

        for (const Clip& clip : track.clips) {
            if (clip.type == ClipType::Midi) {
                const double windowStart = clip.startBeats;
                const double windowEnd = clip.startBeats + clip.lengthBeats;
                for (const MidiNote& note : clip.notes) {
                    double noteStart = clip.startBeats + note.startBeats;
                    double noteEnd = noteStart + note.lengthBeats;
                    if (noteEnd <= windowStart + 1e-9 || noteStart >= windowEnd - 1e-9) continue;
                    noteStart = std::max(noteStart, windowStart);
                    noteEnd = std::min(noteEnd, windowEnd);

                    RenderMidiNote renderNote;
                    renderNote.pitch = note.pitch;
                    renderNote.velocity = note.velocity > 0.0f ? note.velocity : 1.0f;
                    renderNote.startBeats = noteStart;
                    renderNote.lengthBeats = std::max(0.001, noteEnd - noteStart);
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
            renderClip.offsetSeconds = clip.offsetSeconds;
            renderClip.gain = 1.0f;
            renderTrack->clips.push_back(std::move(renderClip));
        }

        // Bypassed slots still get an instance (so their state saves, loads
        // and survives the bypass) but are left out of the plan.
        if (track.instrument) {
            AudioNode* node = ensureInstance(*track.instrument, true);
            if (project.pluginEnabled(*track.instrument)) {
                renderTrack->instrument = node;
            } else {
                renderTrack->instrumentBypassed = true;
            }
        }

        for (const PluginSlot& slot : track.inserts) {
            AudioNode* node = ensureInstance(slot, false);
            if (node && project.pluginEnabled(slot)) {
                renderTrack->inserts.push_back(node);
            }
        }

        for (const AutomationClip& lane : track.automation) {
            if (lane.points.empty()) continue;
            if (lane.target == AutomationTarget::Param && lane.param == track.volumeParam) {
                renderTrack->gainAutomation.push_back(lane);
            } else if (lane.target == AutomationTarget::Param && lane.param == track.panParam) {
                renderTrack->panAutomation.push_back(lane);
            } else if (lane.target == AutomationTarget::PitchBend) {
                renderTrack->pitchAutomation.push_back(lane);
            }
        }
        bakePluginAutomation(track, *renderTrack);

        next->tracks.push_back(std::move(renderTrack));
    }

    // Resolve each track's routing destination and derive a processing order in
    // which a track is handled only after every track feeding into it. `dest` is
    // an index into next->tracks, or -1 for the master bus.
    const std::size_t trackCount = next->tracks.size();
    std::vector<int> dest(trackCount, -1);
    for (std::size_t i = 0; i < trackCount; ++i) {
        const TrackId output = project.tracks()[i].output;
        if (output == kMasterTrackId) continue;
        for (std::size_t j = 0; j < trackCount; ++j) {
            if (j != i && project.tracks()[j].id == output) {
                dest[i] = static_cast<int>(j);
                break;
            }
        }
    }

    std::vector<int> indegree(trackCount, 0);
    for (std::size_t i = 0; i < trackCount; ++i) {
        if (dest[i] >= 0) ++indegree[static_cast<std::size_t>(dest[i])];
    }
    next->order.reserve(trackCount);
    for (std::size_t i = 0; i < trackCount; ++i) {
        if (indegree[i] == 0) next->order.push_back(i);
    }
    for (std::size_t head = 0; head < next->order.size(); ++head) {
        const std::size_t i = next->order[head];
        if (dest[i] < 0) continue;
        const std::size_t d = static_cast<std::size_t>(dest[i]);
        if (indegree[d] > 0 && --indegree[d] == 0) next->order.push_back(d);
    }
    // Tracks left with unresolved inputs sit on a feedback cycle (or feed one);
    // process them last and send them to the master so the graph stays acyclic.
    for (std::size_t i = 0; i < trackCount; ++i) {
        if (indegree[i] != 0) {
            dest[i] = -1;
            next->order.push_back(i);
        }
    }
    for (std::size_t i = 0; i < trackCount; ++i) {
        next->tracks[i]->outputIndex = dest[i];
    }
    next->buses.assign(trackCount, std::vector<float>(
                                      static_cast<std::size_t>(kScratchChannels) * kScratchFrames,
                                      0.0f));

    auto masterRender = std::make_unique<RenderTrack>();
    masterRender->id = kMasterTrackId;
    for (const PluginSlot& slot : project.master().inserts) {
        AudioNode* node = ensureInstance(slot, false);
        if (node && project.pluginEnabled(slot)) {
            masterRender->inserts.push_back(node);
        }
    }
    for (const AutomationClip& lane : project.master().automation) {
        if (lane.points.empty()) continue;
        if (lane.target == AutomationTarget::Param && lane.param == project.master().volumeParam) {
            masterRender->gainAutomation.push_back(lane);
        } else if (lane.target == AutomationTarget::Param &&
                   lane.param == project.master().panParam) {
            masterRender->panAutomation.push_back(lane);
        }
    }
    bakePluginAutomation(project.master(), *masterRender);

    // Plugin delay compensation: each track's own latency, then path latencies
    // through the routing graph.
    const int maxLatency = static_cast<int>(kMaxPluginLatencySeconds * sampleRate_);
    auto latencyOf = [&](AudioNode* node) {
        return node ? std::clamp(node->latencySamples(), 0, maxLatency) : 0;
    };
    std::vector<int> chain(trackCount, 0);
    for (std::size_t i = 0; i < trackCount; ++i) {
        chain[i] = latencyOf(next->tracks[i]->instrument);
        for (AudioNode* insert : next->tracks[i]->inserts) chain[i] += latencyOf(insert);
    }
    int masterLatency = 0;
    for (AudioNode* insert : masterRender->inserts) masterLatency += latencyOf(insert);
    const LatencyPaths paths = computeLatencyPaths(chain, dest, next->order, masterLatency);
    for (std::size_t i = 0; i < trackCount; ++i) {
        next->tracks[i]->readAheadFrames = paths.readAhead[i];
        next->tracks[i]->downstreamFrames = paths.downstream[i];
    }
    masterRender->readAheadFrames = masterLatency;
    next->maxReadAhead = paths.maxReadAhead;
    latencySnapshot_.clear();
    for (const auto& entry : pluginInstances_) {
        latencySnapshot_[entry.first] = entry.second->latencySamples();
    }

    next->master = std::move(masterRender);

    applyTrackStates(*next, project);

    const RenderPlan* previous = plan_.load(std::memory_order_acquire);
    if (previous && project.transport().playing.load(std::memory_order_relaxed)) {
        queueNoteOffsForRemovedNotes(*previous, *next);
    }
    const RenderPlan* old = plan_.exchange(next, std::memory_order_acq_rel);
    const std::uint64_t generation = audioBlocks_.load(std::memory_order_acquire);
    if (old) {
        retired_.emplace_back(old, generation);
    }
    collectGarbage(generation);
}

bool Engine::pluginHasEditor(std::uint64_t slotId) const {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) return true;
    return it->second->hasEditor();
}

bool Engine::openPluginEditor(std::uint64_t slotId) {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) {
        rebuildPlan(project_);
        it = pluginInstances_.find(slotId);
    }
    return it != pluginInstances_.end() && it->second->openEditor();
}

void Engine::pruneAssets(const Project& project, const std::vector<Clip>& alsoKeep) {
    std::unordered_set<std::string> keep;
    for (const Clip& clip : alsoKeep) {
        if (!clip.source.empty()) keep.insert(clip.source);
    }
    auto collect = [&](const Track& track) {
        for (const Clip& clip : track.clips) {
            if (!clip.source.empty()) keep.insert(clip.source);
        }
    };
    collect(project.master());
    for (const Track& track : project.tracks()) collect(track);
    assets_.retainOnly(keep);
}

void Engine::releaseAllPlugins() {
    for (auto& entry : pluginInstances_) entry.second->closeEditor();

    // Stopping the device waits out any callback in flight, so nothing on the
    // audio thread can still hold a plan or an instance while they are freed.
    const bool wasRunning = device_ && running_;
    if (wasRunning) ma_device_stop(device_);

    QueuedNoteOff stale[64];
    while (pendingNoteOffs_.pop(stale, 64) > 0) {
    }
    delete plan_.exchange(nullptr, std::memory_order_acq_rel);
    for (const auto& entry : retired_) delete entry.first;
    retired_.clear();
    wasPlaying_ = false;

    pluginInstances_.clear();
    latencySnapshot_.clear();

    if (wasRunning && ma_device_start(device_) != MA_SUCCESS) running_ = false;
}

void Engine::closePluginEditor(std::uint64_t slotId) {
    auto it = pluginInstances_.find(slotId);
    if (it != pluginInstances_.end()) it->second->closeEditor();
}

void Engine::pollPluginEditors() {
    for (auto& entry : pluginInstances_) entry.second->tickEditor();

    // Plugins can change their latency at any time (e.g. toggling lookahead);
    // recompute compensation when one does.
    for (const auto& entry : pluginInstances_) {
        auto known = latencySnapshot_.find(entry.first);
        if (known == latencySnapshot_.end() || known->second != entry.second->latencySamples()) {
            rebuildPlan(project_);
            break;
        }
    }
}

bool Engine::hasOpenPluginEditor() const {
    for (const auto& entry : pluginInstances_) {
        if (entry.second->isEditorOpen()) return true;
    }
    return false;
}

std::vector<PluginParamInfo> Engine::pluginParameters(std::uint64_t slotId) const {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) return {};
    return it->second->parameters();
}

bool Engine::pluginParameterValue(std::uint64_t slotId, std::uint32_t paramId,
                                  double& out) const {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) return false;
    return it->second->parameterValue(paramId, out);
}

bool Engine::pluginParameterText(std::uint64_t slotId, std::uint32_t paramId, double normalized,
                                 std::string& out) const {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) return false;
    return it->second->parameterText(paramId, normalized, out);
}

bool Engine::pluginLastTouched(std::uint64_t slotId, std::uint32_t& paramId,
                               std::uint64_t& serial) const {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) return false;
    return it->second->lastTouchedParameter(paramId, serial);
}

bool Engine::pluginState(std::uint64_t slotId, std::vector<std::uint8_t>& out) const {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) return false;
    return it->second->getState(out);
}

bool Engine::setPluginState(std::uint64_t slotId, const std::vector<std::uint8_t>& data) {
    auto it = pluginInstances_.find(slotId);
    if (it == pluginInstances_.end()) return false;
    return it->second->setState(data);
}

void Engine::setTrackGain(TrackId id, float gain) {
    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    if (!plan) return;
    if (plan->master && plan->master->id == id) {
        plan->master->gain.store(gain, std::memory_order_relaxed);
        return;
    }
    for (const auto& track : plan->tracks) {
        if (track->id == id) {
            track->gain.store(gain, std::memory_order_relaxed);
            return;
        }
    }
}

void Engine::applyTrackStates(const RenderPlan& plan, const Project& project) {
    const std::size_t n = plan.tracks.size();
    std::vector<char> mute(n, 0);
    std::vector<char> solo(n, 0);
    bool anySolo = false;

    for (std::size_t i = 0; i < n; ++i) {
        const Track* track = project.findTrack(plan.tracks[i]->id);
        if (!track) continue;
        mute[i] = project.params().value(track->muteParam) > 0.5f ? 1 : 0;
        solo[i] = project.params().value(track->soloParam) > 0.5f ? 1 : 0;
        anySolo = anySolo || solo[i] != 0;
        plan.tracks[i]->gain.store(project.params().value(track->volumeParam),
                                   std::memory_order_relaxed);
        plan.tracks[i]->pan.store(project.params().value(track->panParam),
                                  std::memory_order_relaxed);
    }

    auto destOf = [&](std::size_t i) -> int { return plan.tracks[i]->outputIndex; };

    std::vector<char> sourceGate(n, 0);
    std::vector<char> outputGate(n, 0);

    if (anySolo) {
        // A soloed track's own generators play, and so do those of any track
        // routing into it (soloing a bus plays its whole submix). A track keeps
        // its own mute.
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t j = i;
            for (std::size_t guard = 0; guard <= n; ++guard) {
                if (solo[j]) {
                    sourceGate[i] = mute[i] ? 0 : 1;
                    break;
                }
                const int dest = destOf(j);
                if (dest < 0 || static_cast<std::size_t>(dest) >= n) break;
                j = static_cast<std::size_t>(dest);
            }
        }

        // Everything downstream of an enabled source stays open to the master.
        // Solo overrides mute along that path, so a bus on the way to a soloed
        // track is not silenced by its own mute.
        for (std::size_t i = 0; i < n; ++i) {
            if (!sourceGate[i] && !solo[i]) continue;
            std::size_t j = i;
            for (std::size_t guard = 0; guard <= n; ++guard) {
                outputGate[j] = 1;
                const int dest = destOf(j);
                if (dest < 0 || static_cast<std::size_t>(dest) >= n) break;
                j = static_cast<std::size_t>(dest);
            }
        }
    } else {
        // No solo: every track's generators play, and a mute closes that track's
        // output (dropping whatever was routed into it as well).
        for (std::size_t i = 0; i < n; ++i) {
            sourceGate[i] = 1;
            outputGate[i] = mute[i] ? 0 : 1;
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        plan.tracks[i]->sourceGate.store(sourceGate[i] != 0, std::memory_order_relaxed);
        plan.tracks[i]->outputGate.store(outputGate[i] != 0, std::memory_order_relaxed);
    }

    if (plan.master) {
        plan.master->gain.store(project.params().value(project.master().volumeParam),
                                std::memory_order_relaxed);
        plan.master->pan.store(project.params().value(project.master().panParam),
                               std::memory_order_relaxed);
        plan.master->mute.store(project.params().value(project.master().muteParam) > 0.5f,
                                std::memory_order_relaxed);
    }
}

void Engine::syncTrackGains(const Project& project) {
    const RenderPlan* plan = plan_.load(std::memory_order_acquire);
    if (!plan) return;
    applyTrackStates(*plan, project);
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
