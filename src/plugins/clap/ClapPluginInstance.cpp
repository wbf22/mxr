#include "plugins/clap/ClapPluginInstance.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <poll.h>
#endif

#include "engine/AudioNode.h"
#include "plugins/clap/ClapEditor.h"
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
        if (editor_) {
            destroyClapEditor(editor_);
            editor_ = nullptr;
        }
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
        gui_ = static_cast<const clap_plugin_gui_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_GUI));
        fdSupport_ = static_cast<const clap_plugin_posix_fd_support_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_POSIX_FD_SUPPORT));
        timerSupport_ = static_cast<const clap_plugin_timer_support_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_TIMER_SUPPORT));
        params_ = static_cast<const clap_plugin_params_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
        latency_ = static_cast<const clap_plugin_latency_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_LATENCY));
        cacheParamRanges();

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
            const std::uint32_t index = pendingEventCount_;

            // CC and pitch bend always travel as raw MIDI (the CLAP note dialect
            // has no native equivalent).
            if (src.type == MidiEvent::Type::ControlChange ||
                src.type == MidiEvent::Type::PitchBend) {
                clap_event_midi_t event{};
                event.header.size = sizeof(clap_event_midi_t);
                event.header.time = time;
                event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                event.header.type = CLAP_EVENT_MIDI;
                event.port_index = 0;
                if (src.type == MidiEvent::Type::ControlChange) {
                    event.data[0] = static_cast<std::uint8_t>(0xB0 | (src.channel & 0x0f));
                    event.data[1] = static_cast<std::uint8_t>(src.controller & 0x7f);
                    event.data[2] = static_cast<std::uint8_t>(src.value & 0x7f);
                } else {
                    event.data[0] = static_cast<std::uint8_t>(0xE0 | (src.channel & 0x0f));
                    event.data[1] = static_cast<std::uint8_t>(src.value & 0x7f);        // LSB
                    event.data[2] = static_cast<std::uint8_t>((src.value >> 7) & 0x7f); // MSB
                }
                midiEvents_[index] = event;
                eventKind_[index] = 1;
                pendingEventCount_ = index + 1;
                continue;
            }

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
                noteEvents_[index] = event;
                eventKind_[index] = 0;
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
                midiEvents_[index] = event;
                eventKind_[index] = 1;
            }
            pendingEventCount_ = index + 1;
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
        transport_.tsig_num = static_cast<std::uint16_t>(ctx.timeSigNumerator);
        transport_.tsig_denom = static_cast<std::uint16_t>(ctx.timeSigDenominator);
        transport_.bar_start = static_cast<clap_beattime>(
            std::llround(ctx.barStartBeats * (double)CLAP_BEATTIME_FACTOR));
        transport_.bar_number = ctx.barNumber;
        if (ctx.looping) {
            transport_.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
            transport_.loop_start_beats = static_cast<clap_beattime>(
                std::llround(ctx.loopStartBeats * (double)CLAP_BEATTIME_FACTOR));
            transport_.loop_end_beats = static_cast<clap_beattime>(
                std::llround(ctx.loopEndBeats * (double)CLAP_BEATTIME_FACTOR));
        }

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

    bool hasEditor() const override { return gui_ != nullptr && clapEditorAvailable(); }

    bool openEditor() override {
        if (!gui_ || !plugin_) return false;
        if (!editor_) editor_ = createClapEditor(plugin_, gui_);
        if (!editor_) return false;
        if (!showClapEditor(editor_)) {
            destroyClapEditor(editor_);
            editor_ = nullptr;
            return false;
        }
        return true;
    }

    void closeEditor() override {
        if (editor_) hideClapEditor(editor_);
    }

    bool isEditorOpen() const override { return editor_ && isClapEditorVisible(editor_); }

    void tickEditor() override {
        pollClapEditorEvents();
        if (callbackRequested_.exchange(false) && plugin_) {
            plugin_->on_main_thread(plugin_);
        }
        serviceFds();
        serviceTimers();
        if (!editor_) return;
        if (hasPendingResize_.exchange(false)) {
            resizeClapEditorParent(editor_, pendingResizeWidth_.load(), pendingResizeHeight_.load());
        }
        if (pendingShow_.exchange(false)) showClapEditor(editor_);
        if (pendingHide_.exchange(false)) hideClapEditor(editor_);
    }

    int latencySamples() const override {
        // CLAP only allows querying latency while the plugin is activated.
        if (!latency_ || !plugin_ || !active_) return 0;
        return static_cast<int>(latency_->get(plugin_));
    }

    std::vector<PluginParamInfo> parameters() const override {
        std::vector<PluginParamInfo> out;
        if (!params_ || !plugin_) return out;
        const std::uint32_t count = params_->count(plugin_);
        for (std::uint32_t i = 0; i < count; ++i) {
            clap_param_info_t info{};
            if (!params_->get_info(plugin_, i, &info)) continue;
            if ((info.flags & CLAP_PARAM_IS_AUTOMATABLE) == 0) continue;
            if (info.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) continue;
            PluginParamInfo param;
            param.id = info.id;
            param.name = info.name;
            const double span = info.max_value - info.min_value;
            param.defaultValue = span > 0.0 ? (info.default_value - info.min_value) / span : 0.0;
            out.push_back(std::move(param));
        }
        return out;
    }

    bool parameterValue(std::uint32_t id, double& normalized) const override {
        if (!params_ || !plugin_) return false;
        const ParamRangeEntry* range = findParamRange(id);
        if (!range) return false;
        double plain = 0.0;
        if (!params_->get_value(plugin_, id, &plain)) return false;
        const double span = range->max - range->min;
        normalized = span > 0.0 ? std::clamp((plain - range->min) / span, 0.0, 1.0) : 0.0;
        return true;
    }

    void setParameter(std::uint32_t id, double normalized) override {
        if (pendingEventCount_ >= kMaxEvents) return;
        const ParamRangeEntry* range = findParamRange(id);
        if (!range) return;
        double plain = range->min + std::clamp(normalized, 0.0, 1.0) * (range->max - range->min);
        if (range->stepped) plain = std::round(plain);

        clap_event_param_value_t event{};
        event.header.size = sizeof(clap_event_param_value_t);
        event.header.time = 0;
        event.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        event.header.type = CLAP_EVENT_PARAM_VALUE;
        event.param_id = id;
        event.cookie = range->cookie;
        event.note_id = -1;
        event.port_index = -1;
        event.channel = -1;
        event.key = -1;
        event.value = plain;
        const std::uint32_t index = pendingEventCount_;
        paramEvents_[index] = event;
        eventKind_[index] = 2;
        pendingEventCount_ = index + 1;
    }

    bool parameterText(std::uint32_t id, double normalized, std::string& out) const override {
        if (!params_ || !plugin_ || !params_->value_to_text) return false;
        const ParamRangeEntry* range = findParamRange(id);
        if (!range) return false;
        double plain = range->min + std::clamp(normalized, 0.0, 1.0) * (range->max - range->min);
        if (range->stepped) plain = std::round(plain);
        char text[128] = {};
        if (!params_->value_to_text(plugin_, id, plain, text, sizeof(text))) return false;
        out = text;
        return !out.empty();
    }

    bool lastTouchedParameter(std::uint32_t& id, std::uint64_t& serial) const override {
        serial = touch_.serial.load(std::memory_order_acquire);
        id = touch_.id.load(std::memory_order_relaxed);
        return serial != 0;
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
    void serviceFds() {
#ifndef _WIN32
        if (!fdSupport_ || !fdSupport_->on_fd || fds_.empty()) return;
        const std::vector<FdEntry> fds = fds_;
        for (const FdEntry& entry : fds) {
            pollfd p{entry.fd, 0, 0};
            if (entry.flags & CLAP_POSIX_FD_READ) p.events |= POLLIN;
            if (entry.flags & CLAP_POSIX_FD_WRITE) p.events |= POLLOUT;
            if (p.events == 0) continue;
            if (::poll(&p, 1, 0) <= 0) continue;
            std::uint32_t out = 0;
            if (p.revents & POLLIN) out |= CLAP_POSIX_FD_READ;
            if (p.revents & POLLOUT) out |= CLAP_POSIX_FD_WRITE;
            if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) out |= CLAP_POSIX_FD_ERROR;
            if (out) fdSupport_->on_fd(plugin_, entry.fd, out);
        }
#endif
    }

    void serviceTimers() {
        if (!timerSupport_ || !timerSupport_->on_timer || timers_.empty()) return;
        const auto now = std::chrono::steady_clock::now();
        std::vector<clap_id> due;
        for (TimerEntry& timer : timers_) {
            if (timer.next <= now) {
                due.push_back(timer.id);
                timer.next = now + std::chrono::milliseconds(timer.periodMs);
            }
        }
        for (clap_id id : due) {
            const bool alive = std::any_of(timers_.begin(), timers_.end(),
                                           [id](const TimerEntry& t) { return t.id == id; });
            if (alive) timerSupport_->on_timer(plugin_, id);
        }
    }

    static const void* CLAP_ABI hostGetExtension(const clap_host_t* host, const char* id) {
        if (!host || !id) return nullptr;
        if (std::strcmp(id, CLAP_EXT_LOG) == 0) return &hostLog_;
        if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &hostThreadCheck_;
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &hostLatency_;
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &hostState_;
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &hostAudioPorts_;
        if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &hostNotePorts_;
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) return &hostTail_;
        if (std::strcmp(id, CLAP_EXT_GUI) == 0) return &hostGui_;
        if (std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT) == 0) return &hostPosixFd_;
        if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) return &hostTimer_;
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

    static void CLAP_ABI hostGuiResizeHintsChanged(const clap_host_t*) {}
    static bool CLAP_ABI hostGuiRequestResize(const clap_host_t* host, std::uint32_t width,
                                              std::uint32_t height) {
        auto* self = static_cast<ClapInstance*>(host->host_data);
        self->pendingResizeWidth_.store(width);
        self->pendingResizeHeight_.store(height);
        self->hasPendingResize_.store(true);
        return true;
    }
    static bool CLAP_ABI hostGuiRequestShow(const clap_host_t* host) {
        static_cast<ClapInstance*>(host->host_data)->pendingShow_.store(true);
        return true;
    }
    static bool CLAP_ABI hostGuiRequestHide(const clap_host_t* host) {
        static_cast<ClapInstance*>(host->host_data)->pendingHide_.store(true);
        return true;
    }
    static void CLAP_ABI hostGuiClosed(const clap_host_t* host, bool /*wasDestroyed*/) {
        static_cast<ClapInstance*>(host->host_data)->pendingHide_.store(true);
    }

    static bool CLAP_ABI hostPosixFdRegister(const clap_host_t* host, int fd, std::uint32_t flags) {
        auto* self = static_cast<ClapInstance*>(host->host_data);
        for (FdEntry& entry : self->fds_) {
            if (entry.fd == fd) {
                entry.flags = flags;
                return true;
            }
        }
        self->fds_.push_back({fd, flags});
        return true;
    }
    static bool CLAP_ABI hostPosixFdModify(const clap_host_t* host, int fd, std::uint32_t flags) {
        auto* self = static_cast<ClapInstance*>(host->host_data);
        for (FdEntry& entry : self->fds_) {
            if (entry.fd == fd) {
                entry.flags = flags;
                return true;
            }
        }
        return false;
    }
    static bool CLAP_ABI hostPosixFdUnregister(const clap_host_t* host, int fd) {
        auto* self = static_cast<ClapInstance*>(host->host_data);
        self->fds_.erase(std::remove_if(self->fds_.begin(), self->fds_.end(),
                                        [fd](const FdEntry& e) { return e.fd == fd; }),
                         self->fds_.end());
        return true;
    }

    static bool CLAP_ABI hostTimerRegister(const clap_host_t* host, std::uint32_t periodMs,
                                           clap_id* timerId) {
        auto* self = static_cast<ClapInstance*>(host->host_data);
        if (!timerId) return false;
        const clap_id id = self->nextTimerId_++;
        self->timers_.push_back(
            {id, std::max<std::uint32_t>(1, periodMs),
             std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max<std::uint32_t>(1, periodMs))});
        *timerId = id;
        return true;
    }
    static bool CLAP_ABI hostTimerUnregister(const clap_host_t* host, clap_id timerId) {
        auto* self = static_cast<ClapInstance*>(host->host_data);
        self->timers_.erase(std::remove_if(self->timers_.begin(), self->timers_.end(),
                                           [timerId](const TimerEntry& t) { return t.id == timerId; }),
                            self->timers_.end());
        return true;
    }

    static std::uint32_t CLAP_ABI inputEventsSize(const clap_input_events_t* list) {
        return static_cast<ClapInstance*>(list->ctx)->pendingEventCount_;
    }
    static const clap_event_header_t* CLAP_ABI inputEventsGet(const clap_input_events_t* list,
                                                               std::uint32_t index) {
        auto* self = static_cast<ClapInstance*>(list->ctx);
        if (index >= self->pendingEventCount_) return nullptr;
        if (self->eventKind_[index] == 0) return &self->noteEvents_[index].header;
        if (self->eventKind_[index] == 2) return &self->paramEvents_[index].header;
        return &self->midiEvents_[index].header;
    }
    // Parameter edits made in the plugin's own window arrive here during
    // processing; record them for "learn" and unsaved-change tracking.
    static bool CLAP_ABI outputEventsPush(const clap_output_events_t* list,
                                          const clap_event_header_t* event) {
        if (!event || event->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
        auto* self = static_cast<ClapInstance*>(list->ctx);
        if (event->type == CLAP_EVENT_PARAM_GESTURE_BEGIN) {
            self->touch_.record(
                reinterpret_cast<const clap_event_param_gesture_t*>(event)->param_id);
        } else if (event->type == CLAP_EVENT_PARAM_VALUE) {
            self->touch_.record(reinterpret_cast<const clap_event_param_value_t*>(event)->param_id);
        }
        return true;
    }

    struct ParamRangeEntry {
        clap_id id = 0;
        double min = 0.0;
        double max = 1.0;
        bool stepped = false;
        void* cookie = nullptr;
    };

    // Ranges are read once on the main thread so the audio thread can convert
    // normalized automation to plain values without calling into the plugin.
    void cacheParamRanges() {
        paramRanges_.clear();
        if (!params_) return;
        const std::uint32_t count = params_->count(plugin_);
        paramRanges_.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            clap_param_info_t info{};
            if (!params_->get_info(plugin_, i, &info)) continue;
            paramRanges_.push_back({info.id, info.min_value, info.max_value,
                                    (info.flags & CLAP_PARAM_IS_STEPPED) != 0, info.cookie});
        }
        std::sort(paramRanges_.begin(), paramRanges_.end(),
                  [](const ParamRangeEntry& a, const ParamRangeEntry& b) { return a.id < b.id; });
    }

    const ParamRangeEntry* findParamRange(clap_id id) const {
        auto it = std::lower_bound(
            paramRanges_.begin(), paramRanges_.end(), id,
            [](const ParamRangeEntry& entry, clap_id value) { return entry.id < value; });
        return it != paramRanges_.end() && it->id == id ? &*it : nullptr;
    }

    static const clap_host_log_t hostLog_;
    static const clap_host_thread_check_t hostThreadCheck_;
    static const clap_host_latency_t hostLatency_;
    static const clap_host_state_t hostState_;
    static const clap_host_audio_ports_t hostAudioPorts_;
    static const clap_host_note_ports_t hostNotePorts_;
    static const clap_host_tail_t hostTail_;
    static const clap_host_gui_t hostGui_;
    static const clap_host_posix_fd_support_t hostPosixFd_;
    static const clap_host_timer_support_t hostTimer_;

    std::shared_ptr<ClapModule> module_;
    const clap_plugin_t* plugin_ = nullptr;
    clap_host_t host_{};

    const clap_plugin_audio_ports_t* audioPorts_ = nullptr;
    const clap_plugin_note_ports_t* notePorts_ = nullptr;
    const clap_plugin_state_t* state_ = nullptr;
    const clap_plugin_params_t* params_ = nullptr;
    const clap_plugin_latency_t* latency_ = nullptr;
    std::vector<ParamRangeEntry> paramRanges_;
    ParamTouch touch_;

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
    clap_event_param_value_t paramEvents_[kMaxEvents] = {};
    // 0 = noteEvents_, 1 = midiEvents_, 2 = paramEvents_
    std::uint8_t eventKind_[kMaxEvents] = {};
    std::uint32_t pendingEventCount_ = 0;
    clap_input_events_t inEvents_{};
    clap_output_events_t outEvents_{};

    const clap_plugin_gui_t* gui_ = nullptr;
    const clap_plugin_posix_fd_support_t* fdSupport_ = nullptr;
    const clap_plugin_timer_support_t* timerSupport_ = nullptr;
    ClapEditor* editor_ = nullptr;

    struct FdEntry {
        int fd = -1;
        std::uint32_t flags = 0;
    };
    struct TimerEntry {
        clap_id id = 0;
        std::uint32_t periodMs = 0;
        std::chrono::steady_clock::time_point next;
    };
    std::vector<FdEntry> fds_;
    std::vector<TimerEntry> timers_;
    clap_id nextTimerId_ = 1;

    std::atomic<bool> callbackRequested_{false};
    std::atomic<bool> hasPendingResize_{false};
    std::atomic<std::uint32_t> pendingResizeWidth_{0};
    std::atomic<std::uint32_t> pendingResizeHeight_{0};
    std::atomic<bool> pendingShow_{false};
    std::atomic<bool> pendingHide_{false};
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
const clap_host_gui_t ClapInstance::hostGui_ = {
    &ClapInstance::hostGuiResizeHintsChanged, &ClapInstance::hostGuiRequestResize,
    &ClapInstance::hostGuiRequestShow, &ClapInstance::hostGuiRequestHide,
    &ClapInstance::hostGuiClosed};
const clap_host_posix_fd_support_t ClapInstance::hostPosixFd_ = {
    &ClapInstance::hostPosixFdRegister, &ClapInstance::hostPosixFdModify,
    &ClapInstance::hostPosixFdUnregister};
const clap_host_timer_support_t ClapInstance::hostTimer_ = {
    &ClapInstance::hostTimerRegister, &ClapInstance::hostTimerUnregister};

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
