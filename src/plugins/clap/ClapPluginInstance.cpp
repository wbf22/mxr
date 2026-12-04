#include "plugins/clap/ClapPluginInstance.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "engine/AudioNode.h"
#include "plugins/clap/ClapModule.h"

namespace mxr {
namespace {

constexpr uint32_t kMaxPorts = 8;
constexpr uint32_t kMaxChannels = 2;
constexpr uint32_t kMaxEvents = 1024;

thread_local bool tlsOnAudioThread = false;

struct AudioThreadScope {
    AudioThreadScope() { tlsOnAudioThread = true; }
    ~AudioThreadScope() { tlsOnAudioThread = false; }
};

struct MemoryOStream {
    clap_ostream_t iface{};
    std::vector<std::uint8_t>* data = nullptr;
};

struct MemoryIStream {
    clap_istream_t iface{};
    std::vector<std::uint8_t> data;
    std::size_t pos = 0;
};

std::int64_t CLAP_ABI ostreamWrite(const clap_ostream_t* stream, const void* buffer,
                                   std::uint64_t size) {
    auto* self = static_cast<MemoryOStream*>(stream->ctx);
    const auto* bytes = static_cast<const std::uint8_t*>(buffer);
    self->data->insert(self->data->end(), bytes, bytes + size);
    return static_cast<std::int64_t>(size);
}

std::int64_t CLAP_ABI istreamRead(const clap_istream_t* stream, void* buffer, std::uint64_t size) {
    auto* self = static_cast<MemoryIStream*>(stream->ctx);
    const std::size_t remaining = self->data.size() - self->pos;
    const std::size_t count = std::min<std::size_t>(remaining, static_cast<std::size_t>(size));
    if (count > 0) {
        std::memcpy(buffer, self->data.data() + self->pos, count);
        self->pos += count;
    }
    return static_cast<std::int64_t>(count);
}

class ClapInstance : public AudioNode {
public:
    ~ClapInstance() override {
        if (plugin_) {
            if (processing_) plugin_->stop_processing(plugin_);
            if (active_) plugin_->deactivate(plugin_);
            plugin_->destroy(plugin_);
            plugin_ = nullptr;
        }
    }

    bool initialize(const std::shared_ptr<ClapModule>& module, const std::string& pluginId,
                    double sampleRate, int maxBlockSize, bool isInstrument) {
        if (!module) return false;
        module_ = module;
        instrument_ = isInstrument;
        mainThreadId_ = std::this_thread::get_id();

        host_.clap_version = CLAP_VERSION;
        host_.host_data = this;
        host_.name = "mxr";
        host_.vendor = "mxr";
        host_.url = "";
        host_.version = "0.1";
        host_.get_extension = &ClapInstance::hostGetExtension;
        host_.request_restart = &ClapInstance::hostRequestRestart;
        host_.request_process = &ClapInstance::hostRequestProcess;
        host_.request_callback = &ClapInstance::hostRequestCallback;

        const clap_plugin_factory_t* factory = module_->factory();
        plugin_ = factory->create_plugin(factory, &host_, pluginId.c_str());
        if (!plugin_) return false;
        if (!plugin_->init(plugin_)) {
            plugin_->destroy(plugin_);
            plugin_ = nullptr;
            return false;
        }

        audioPorts_ = static_cast<const clap_plugin_audio_ports_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
        notePorts_ = static_cast<const clap_plugin_note_ports_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_NOTE_PORTS));
        state_ = static_cast<const clap_plugin_state_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_STATE));

        if (notePorts_) {
            const std::uint32_t noteInputs = notePorts_->count(plugin_, true);
            if (noteInputs > 0) {
                clap_note_port_info_t info{};
                if (notePorts_->get(plugin_, 0, true, &info)) {
                    noteDialectClap_ = (info.preferred_dialect & CLAP_NOTE_DIALECT_CLAP) != 0;
                }
            }
        }

        if (audioPorts_) {
            inPortCount_ = std::min<std::uint32_t>(audioPorts_->count(plugin_, true), kMaxPorts);
            outPortCount_ = std::min<std::uint32_t>(audioPorts_->count(plugin_, false), kMaxPorts);
            for (std::uint32_t i = 0; i < inPortCount_; ++i) {
                clap_audio_port_info_t info{};
                if (audioPorts_->get(plugin_, i, true, &info)) {
                    inChannels_[i] = std::min<std::uint32_t>(info.channel_count, kMaxChannels);
                } else {
                    inChannels_[i] = 1;
                }
            }
            for (std::uint32_t i = 0; i < outPortCount_; ++i) {
                clap_audio_port_info_t info{};
                if (audioPorts_->get(plugin_, i, false, &info)) {
                    outChannels_[i] = std::min<std::uint32_t>(info.channel_count, kMaxChannels);
                } else {
                    outChannels_[i] = 1;
                }
            }
        }

        inEvents_.ctx = this;
        inEvents_.size = &ClapInstance::inputEventsSize;
        inEvents_.get = &ClapInstance::inputEventsGet;
        outEvents_.ctx = this;
        outEvents_.try_push = &ClapInstance::outputEventsPush;

        transport_.header.size = sizeof(clap_event_transport_t);
        transport_.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        transport_.header.type = CLAP_EVENT_TRANSPORT;

        prepare(sampleRate, maxBlockSize);
        return true;
    }

    bool acceptsMidi() const override { return instrument_; }

    void prepare(double sampleRate, int blockSize) override {
        if (!plugin_) return;
        if (processing_) {
            plugin_->stop_processing(plugin_);
            processing_ = false;
        }
        if (active_) {
            plugin_->deactivate(plugin_);
            active_ = false;
        }

        sampleRate_ = sampleRate;
        maxBlock_ = static_cast<std::uint32_t>(std::max(1, blockSize));

        outPorts_.assign(outPortCount_, {});
        for (std::uint32_t p = 0; p < outPortCount_; ++p) {
            const std::uint32_t channels = std::max<std::uint32_t>(1, outChannels_[p]);
            outPorts_[p].assign(static_cast<std::size_t>(channels) * maxBlock_, 0.0f);
        }

        if (plugin_->activate(plugin_, sampleRate, 1, maxBlock_)) {
            active_ = true;
        }
    }

    void processMidi(const ProcessContext& /*ctx*/, const MidiEvent* events, int count) override {
        if (!instrument_ || !plugin_) return;
        for (int i = 0; i < count; ++i) {
            if (pendingEventCount_ >= kMaxEvents) break;
            const MidiEvent& src = events[i];
            const std::uint32_t time =
                static_cast<std::uint32_t>(std::clamp(src.sampleOffset, 0, static_cast<int>(maxBlock_)));

            if (noteDialectClap_) {
                clap_event_note_t event{};
                event.header.size = sizeof(clap_event_note_t);
                event.header.time = time;
                event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                event.header.type = src.type == MidiEvent::Type::NoteOn ? CLAP_EVENT_NOTE_ON
                                                                       : CLAP_EVENT_NOTE_OFF;
                event.header.flags = CLAP_EVENT_IS_LIVE;
                event.note_id = -1;
                event.port_index = 0;
                event.channel = static_cast<std::int16_t>(src.channel);
                event.key = static_cast<std::int16_t>(src.pitch);
                event.velocity = src.velocity;
                noteEvents_[pendingEventCount_++] = event;
            } else {
                clap_event_midi_t event{};
                event.header.size = sizeof(clap_event_midi_t);
                event.header.time = time;
                event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                event.header.type = CLAP_EVENT_MIDI;
                event.port_index = 0;
                event.data[0] = static_cast<std::uint8_t>(
                    (src.type == MidiEvent::Type::NoteOn ? 0x90 : 0x80) | (src.channel & 0x0f));
                event.data[1] = static_cast<std::uint8_t>(src.pitch & 0x7f);
                event.data[2] = static_cast<std::uint8_t>(
                    std::clamp(static_cast<int>(std::lround(src.velocity * 127.0f)), 0, 127));
                midiEvents_[pendingEventCount_++] = event;
            }
        }
    }

    void allNotesOff() override {
        if (!instrument_ || !plugin_) return;
        for (int channel = 0; channel < 16; ++channel) {
            if (pendingEventCount_ >= kMaxEvents) break;
            MidiEvent event;
            event.type = MidiEvent::Type::NoteOff;
            event.channel = channel;
            event.pitch = -1;
            event.velocity = 0.0f;
            event.sampleOffset = 0;
            processMidi(ProcessContext{}, &event, 1);
        }
    }

    void process(const ProcessContext& ctx, float* const* channels, int numChannels,
                 int numFrames) override {
        if (!plugin_ || !active_ || numFrames <= 0) return;
        AudioThreadScope scope;
        if (!processing_) {
            if (!plugin_->start_processing(plugin_)) return;
            processing_ = true;
        }

        const std::uint32_t frames = static_cast<std::uint32_t>(numFrames);
        for (std::uint32_t p = 0; p < outPortCount_; ++p) {
            std::fill(outPorts_[p].begin(), outPorts_[p].end(), 0.0f);
        }

        for (std::uint32_t p = 0; p < inPortCount_; ++p) {
            inPtrs_[p][0] = channels[0];
            inPtrs_[p][1] = numChannels > 1 ? channels[1] : channels[0];
            inBufs_[p].data32 = inPtrs_[p];
            inBufs_[p].data64 = nullptr;
            inBufs_[p].channel_count = std::max<std::uint32_t>(1, inChannels_[p]);
            inBufs_[p].latency = 0;
            inBufs_[p].constant_mask = 0;
        }
        for (std::uint32_t p = 0; p < outPortCount_; ++p) {
            const std::uint32_t portChannels = std::max<std::uint32_t>(1, outChannels_[p]);
            for (std::uint32_t c = 0; c < portChannels; ++c) {
                outPtrs_[p][c] = outPorts_[p].data() + static_cast<std::size_t>(c) * maxBlock_;
            }
            outBufs_[p].data32 = outPtrs_[p];
            outBufs_[p].data64 = nullptr;
            outBufs_[p].channel_count = portChannels;
            outBufs_[p].latency = 0;
            outBufs_[p].constant_mask = 0;
        }

        transport_.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE |
                           CLAP_TRANSPORT_HAS_SECONDS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
        if (ctx.playing) transport_.flags |= CLAP_TRANSPORT_IS_PLAYING;
        transport_.song_pos_beats =
            static_cast<clap_beattime>(std::llround(ctx.positionBeats * (double)CLAP_BEATTIME_FACTOR));
        transport_.song_pos_seconds = static_cast<clap_sectime>(
            std::llround((ctx.samplePosition / sampleRate_) * (double)CLAP_SECTIME_FACTOR));
        transport_.tempo = ctx.tempo;
        transport_.tempo_inc = 0.0;
        transport_.tsig_num = 4;
        transport_.tsig_denom = 4;

        clap_process_t proc{};
        proc.steady_time = steadyTime_;
        proc.frames_count = frames;
        proc.transport = &transport_;
        proc.audio_inputs = inBufs_;
        proc.audio_outputs = outBufs_;
        proc.audio_inputs_count = inPortCount_;
        proc.audio_outputs_count = outPortCount_;
        proc.in_events = &inEvents_;
        proc.out_events = &outEvents_;

        plugin_->process(plugin_, &proc);

        pendingEventCount_ = 0;
        steadyTime_ += frames;

        if (outPortCount_ > 0 && !outPorts_[0].empty()) {
            const std::uint32_t portChannels = std::max<std::uint32_t>(1, outChannels_[0]);
            std::memcpy(channels[0], outPorts_[0].data(), sizeof(float) * frames);
            if (numChannels > 1) {
                const float* right = portChannels > 1 ? outPorts_[0].data() + maxBlock_
                                                      : outPorts_[0].data();
                std::memcpy(channels[1], right, sizeof(float) * frames);
            }
        }
    }

    void tickEditor() override {
        if (callbackRequested_.exchange(false) && plugin_) {
            plugin_->on_main_thread(plugin_);
        }
    }

    bool getState(std::vector<std::uint8_t>& out) const override {
        if (!state_ || !plugin_) return false;
        MemoryOStream stream;
        stream.data = &out;
        stream.iface.ctx = &stream;
        stream.iface.write = &ostreamWrite;
        out.clear();
        return state_->save(plugin_, &stream.iface);
    }

    bool setState(const std::vector<std::uint8_t>& data) override {
        if (!state_ || !plugin_) return false;
        MemoryIStream stream;
        stream.data = data;
        stream.pos = 0;
        stream.iface.ctx = &stream;
        stream.iface.read = &istreamRead;
        return state_->load(plugin_, &stream.iface);
    }

private:
    static const void* CLAP_ABI hostGetExtension(const clap_host_t* host, const char* id) {
        if (!host || !id) return nullptr;
        if (std::strcmp(id, CLAP_EXT_LOG) == 0) return &hostLog_;
        if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &hostThreadCheck_;
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &hostLatency_;
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &hostState_;
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &hostAudioPorts_;
        if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &hostNotePorts_;
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) return &hostTail_;
        return nullptr;
    }

    static void CLAP_ABI hostRequestRestart(const clap_host_t*) {}
    static void CLAP_ABI hostRequestProcess(const clap_host_t*) {}
    static void CLAP_ABI hostRequestCallback(const clap_host_t* host) {
        static_cast<ClapInstance*>(host->host_data)->callbackRequested_.store(true);
    }

    static void CLAP_ABI hostLog(const clap_host_t*, clap_log_severity, const char*) {}

    static bool CLAP_ABI hostThreadCheckMain(const clap_host_t* host) {
        const auto* self = static_cast<const ClapInstance*>(host->host_data);
        return std::this_thread::get_id() == self->mainThreadId_;
    }
    static bool CLAP_ABI hostThreadCheckAudio(const clap_host_t*) { return tlsOnAudioThread; }

    static void CLAP_ABI hostLatencyChanged(const clap_host_t*) {}
    static void CLAP_ABI hostStateMarkDirty(const clap_host_t*) {}
    static void CLAP_ABI hostTailChanged(const clap_host_t*) {}
    static void CLAP_ABI hostAudioPortsRescan(const clap_host_t*, std::uint32_t) {}
    static bool CLAP_ABI hostAudioPortsIsRescanSupported(const clap_host_t*, std::uint32_t) {
        return false;
    }
    static std::uint32_t CLAP_ABI hostNotePortsSupportedDialects(const clap_host_t*) {
        return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    }
    static void CLAP_ABI hostNotePortsRescan(const clap_host_t*, std::uint32_t) {}

    static std::uint32_t CLAP_ABI inputEventsSize(const clap_input_events_t* list) {
        return static_cast<ClapInstance*>(list->ctx)->pendingEventCount_;
    }
    static const clap_event_header_t* CLAP_ABI inputEventsGet(const clap_input_events_t* list,
                                                               std::uint32_t index) {
        auto* self = static_cast<ClapInstance*>(list->ctx);
        if (index >= self->pendingEventCount_) return nullptr;
        if (self->noteDialectClap_) return &self->noteEvents_[index].header;
        return &self->midiEvents_[index].header;
    }
    static bool CLAP_ABI outputEventsPush(const clap_output_events_t*, const clap_event_header_t*) {
        return false;
    }

    static const clap_host_log_t hostLog_;
    static const clap_host_thread_check_t hostThreadCheck_;
    static const clap_host_latency_t hostLatency_;
    static const clap_host_state_t hostState_;
    static const clap_host_audio_ports_t hostAudioPorts_;
    static const clap_host_note_ports_t hostNotePorts_;
    static const clap_host_tail_t hostTail_;

    std::shared_ptr<ClapModule> module_;
    const clap_plugin_t* plugin_ = nullptr;
    clap_host_t host_{};

    const clap_plugin_audio_ports_t* audioPorts_ = nullptr;
    const clap_plugin_note_ports_t* notePorts_ = nullptr;
    const clap_plugin_state_t* state_ = nullptr;

    bool instrument_ = false;
    bool noteDialectClap_ = true;
    bool active_ = false;
    bool processing_ = false;
    double sampleRate_ = 48000.0;
    std::uint32_t maxBlock_ = 512;
    std::int64_t steadyTime_ = 0;
    std::thread::id mainThreadId_;

    std::uint32_t inPortCount_ = 0;
    std::uint32_t outPortCount_ = 0;
    std::uint32_t inChannels_[kMaxPorts] = {};
    std::uint32_t outChannels_[kMaxPorts] = {};
    clap_audio_buffer_t inBufs_[kMaxPorts] = {};
    clap_audio_buffer_t outBufs_[kMaxPorts] = {};
    float* inPtrs_[kMaxPorts][kMaxChannels] = {};
    float* outPtrs_[kMaxPorts][kMaxChannels] = {};
    std::vector<std::vector<float>> outPorts_;

    clap_event_transport_t transport_{};
    clap_event_note_t noteEvents_[kMaxEvents] = {};
    clap_event_midi_t midiEvents_[kMaxEvents] = {};
    std::uint32_t pendingEventCount_ = 0;
    clap_input_events_t inEvents_{};
    clap_output_events_t outEvents_{};

    std::atomic<bool> callbackRequested_{false};
};

const clap_host_log_t ClapInstance::hostLog_ = {&ClapInstance::hostLog};
const clap_host_thread_check_t ClapInstance::hostThreadCheck_ = {
    &ClapInstance::hostThreadCheckMain, &ClapInstance::hostThreadCheckAudio};
const clap_host_latency_t ClapInstance::hostLatency_ = {&ClapInstance::hostLatencyChanged};
const clap_host_state_t ClapInstance::hostState_ = {&ClapInstance::hostStateMarkDirty};
const clap_host_audio_ports_t ClapInstance::hostAudioPorts_ = {
    &ClapInstance::hostAudioPortsIsRescanSupported, &ClapInstance::hostAudioPortsRescan};
const clap_host_note_ports_t ClapInstance::hostNotePorts_ = {
    &ClapInstance::hostNotePortsSupportedDialects, &ClapInstance::hostNotePortsRescan};
const clap_host_tail_t ClapInstance::hostTail_ = {&ClapInstance::hostTailChanged};

} // namespace

std::unique_ptr<AudioNode> createClapPluginInstance(std::shared_ptr<ClapModule> module,
                                                    const std::string& pluginId, double sampleRate,
                                                    int maxBlockSize, bool isInstrument) {
    auto instance = std::make_unique<ClapInstance>();
    if (!instance->initialize(module, pluginId, sampleRate, maxBlockSize, isInstrument)) {
        return nullptr;
    }
    return instance;
}

} // namespace mxr
