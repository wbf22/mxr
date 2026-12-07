#include "plugins/vst3/Vst3PluginInstance.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "engine/AudioNode.h"
#include "engine/SpscQueue.h"
#include "plugins/vst3/Vst3Editor.h"
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/hosting/connectionproxy.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "public.sdk/source/vst/utility/uid.h"

namespace st = Steinberg;
namespace vst = Steinberg::Vst;

namespace mxr {
namespace {

// A parameter change passed between the controller and the processor. Never
// touches either side directly from the wrong thread.
struct PendingParamChange {
    vst::ParamID id = 0;
    vst::ParamValue value = 0.0;
};

using GuiParamQueue = SpscQueue<PendingParamChange, 1024>;

// Receives edits the user makes in the plugin's own window. The host is
// responsible for forwarding them to the processor (queued to the audio
// thread), and records the touch for "learn".
class ComponentHandler : public st::U::Implements<st::U::Directly<vst::IComponentHandler>> {
public:
    ComponentHandler(GuiParamQueue* toProcessor, ParamTouch* touch)
        : toProcessor_(toProcessor), touch_(touch) {}

    st::tresult PLUGIN_API beginEdit(vst::ParamID id) SMTG_OVERRIDE {
        touch_->record(id);
        return st::kResultOk;
    }
    st::tresult PLUGIN_API performEdit(vst::ParamID id, vst::ParamValue value) SMTG_OVERRIDE {
        touch_->record(id);
        toProcessor_->push({id, value});
        return st::kResultOk;
    }
    st::tresult PLUGIN_API endEdit(vst::ParamID) SMTG_OVERRIDE { return st::kResultOk; }
    st::tresult PLUGIN_API restartComponent(st::int32) SMTG_OVERRIDE { return st::kResultOk; }

private:
    GuiParamQueue* toProcessor_;
    ParamTouch* touch_;
};

// A minimal in-memory IBStream used for getting/setting plugin state.
class MemoryStream : public st::U::Implements<st::U::Directly<st::IBStream>> {
public:
    st::tresult PLUGIN_API read(void* buffer, st::int32 numBytes,
                                st::int32* numBytesRead) override {
        const std::size_t remaining =
            pos_ < data_.size() ? data_.size() - static_cast<std::size_t>(pos_) : 0;
        const st::int32 count =
            static_cast<st::int32>(std::min<std::size_t>(remaining, static_cast<std::size_t>(
                                                                        std::max(0, numBytes))));
        if (count > 0 && buffer) {
            std::memcpy(buffer, data_.data() + pos_, static_cast<std::size_t>(count));
        }
        pos_ += count;
        if (numBytesRead) *numBytesRead = count;
        return st::kResultOk;
    }

    st::tresult PLUGIN_API write(void* buffer, st::int32 numBytes,
                                 st::int32* numBytesWritten) override {
        const st::int32 count = std::max(0, numBytes);
        if (count > 0 && buffer) {
            const std::size_t end = static_cast<std::size_t>(pos_ + count);
            if (end > data_.size()) data_.resize(end);
            std::memcpy(data_.data() + pos_, buffer, static_cast<std::size_t>(count));
        }
        pos_ += count;
        if (numBytesWritten) *numBytesWritten = count;
        return st::kResultOk;
    }

    st::tresult PLUGIN_API seek(st::int64 pos, st::int32 mode, st::int64* result) override {
        st::int64 base = 0;
        if (mode == kIBSeekCur) base = pos_;
        else if (mode == kIBSeekEnd) base = static_cast<st::int64>(data_.size());
        const st::int64 target = base + pos;
        if (target < 0) return st::kResultFalse;
        pos_ = target;
        if (result) *result = pos_;
        return st::kResultOk;
    }

    st::tresult PLUGIN_API tell(st::int64* pos) override {
        if (pos) *pos = pos_;
        return st::kResultOk;
    }

    std::vector<std::uint8_t> data_;
    st::int64 pos_ = 0;
};

// Host -> processor parameter queues preallocated at init so setParameter never
// allocates on the audio thread. Changes beyond this many distinct parameters in
// one block are dropped.
constexpr st::int32 kMaxParamQueues = 64;

std::string utf16ToUtf8(const vst::TChar* text, std::size_t maxLength) {
    std::string out;
    for (std::size_t i = 0; i < maxLength && text[i] != 0; ++i) {
        std::uint32_t c = static_cast<std::uint16_t>(text[i]);
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < maxLength) {
            const std::uint32_t low = static_cast<std::uint16_t>(text[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            }
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

class Vst3Instance : public AudioNode {
public:
    ~Vst3Instance() override {
        if (editor_) {
            destroyVst3Editor(editor_);
            editor_ = nullptr;
        }
        if (processor_) {
            processor_->setProcessing(false);
        }
        if (component_) {
            component_->setActive(false);
        }
        if (controller_) {
            controller_->setComponentHandler(nullptr);
        }
        if (componentCP_) componentCP_->disconnect();
        if (controllerCP_) controllerCP_->disconnect();

        if (component_) {
            if (auto base = st::U::cast<st::IPluginBase>(component_)) {
                base->terminate();
            }
        }
        auto componentAsController = st::U::cast<vst::IEditController>(component_);
        if (controller_ && controller_.get() != componentAsController.get()) {
            if (auto base = st::U::cast<st::IPluginBase>(controller_)) {
                base->terminate();
            }
        }
    }

    bool initialize(const VST3::Hosting::Module::Ptr& module, const std::string& classUid,
                    double sampleRate, int maxBlockSize, bool isInstrument) {
        if (!module) return false;
        module_ = module;
        instrument_ = isInstrument;
        maxBlock_ = std::max(1, maxBlockSize);

        const VST3::Hosting::PluginFactory& factory = module_->getFactory();
        if (st::FUnknown* context = vst3PluginFactoryContext()) {
            factory.setHostContext(context);
        } else {
            factory.setHostContext(&hostApp_);
        }

        bool found = false;
        VST3::UID classId;
        for (const VST3::Hosting::ClassInfo& cls : factory.classInfos()) {
            if (cls.ID().toString() == classUid) {
                classId = cls.ID();
                found = true;
                break;
            }
        }
        if (!found) return false;

        component_ = factory.createInstance<vst::IComponent>(classId);
        if (!component_) return false;

        auto componentBase = st::U::cast<st::IPluginBase>(component_);
        if (!componentBase || componentBase->initialize(&hostApp_) != st::kResultOk) return false;

        bool singleComponent = false;
        vst::IEditController* rawController = nullptr;
        if (component_->queryInterface(vst::IEditController::iid,
                                       reinterpret_cast<void**>(&rawController)) == st::kResultTrue) {
            controller_ = st::owned(rawController);
            singleComponent = true;
        } else {
            st::TUID controllerCid;
            if (component_->getControllerClassId(controllerCid) != st::kResultTrue) return false;
            controller_ = factory.createInstance<vst::IEditController>(VST3::UID(controllerCid));
        }
        if (!controller_) return false;

        if (!singleComponent) {
            auto controllerBase = st::U::cast<st::IPluginBase>(controller_);
            if (!controllerBase || controllerBase->initialize(&hostApp_) != st::kResultOk) {
                return false;
            }

            auto componentPoint = st::U::cast<vst::IConnectionPoint>(component_);
            auto controllerPoint = st::U::cast<vst::IConnectionPoint>(controller_);
            if (!componentPoint || !controllerPoint) return false;

            componentCP_ = st::owned(new vst::ConnectionProxy(componentPoint.get()));
            controllerCP_ = st::owned(new vst::ConnectionProxy(controllerPoint.get()));
            componentCP_->connect(controllerPoint.get());
            controllerCP_->connect(componentPoint.get());
        }

        handler_ = st::owned(new ComponentHandler(&guiParamChanges_, &touch_));
        controller_->setComponentHandler(handler_.get());

        processor_ = st::U::cast<vst::IAudioProcessor>(component_);
        if (!processor_) return false;

        vst::ProcessSetup setup{};
        setup.processMode = vst::kRealtime;
        setup.symbolicSampleSize = vst::kSample32;
        setup.maxSamplesPerBlock = maxBlockSize;
        setup.sampleRate = sampleRate;
        if (processor_->setupProcessing(setup) != st::kResultOk) return false;

        // Only activate the buses the plugin marks as default-active. Activating
        // every aux bus and pointing them all at the same buffer lets a plugin
        // clobber its main output with the silence it writes to unused buses.
        const st::int32 inputBuses = component_->getBusCount(vst::kAudio, vst::kInput);
        for (st::int32 i = 0; i < inputBuses; ++i) {
            vst::BusInfo info{};
            component_->getBusInfo(vst::kAudio, vst::kInput, i, info);
            component_->activateBus(vst::kAudio, vst::kInput, i,
                                    (info.flags & vst::BusInfo::kDefaultActive) != 0);
        }

        numOutputBuses_ = component_->getBusCount(vst::kAudio, vst::kOutput);
        const std::size_t outCount = static_cast<std::size_t>(std::max<st::int32>(0, numOutputBuses_));
        outBusChannels_.assign(outCount, 0);
        outBusActive_.assign(outCount, false);
        outBusData_.assign(outCount, {});
        outBusPtrs_.assign(outCount, {});
        bool anyOutputActive = false;
        for (st::int32 i = 0; i < numOutputBuses_; ++i) {
            vst::BusInfo info{};
            if (component_->getBusInfo(vst::kAudio, vst::kOutput, i, info) != st::kResultTrue) {
                continue;
            }
            outBusChannels_[i] = info.channelCount;
            outBusActive_[i] = (info.flags & vst::BusInfo::kDefaultActive) != 0;
            anyOutputActive = anyOutputActive || outBusActive_[i];
        }
        if (!anyOutputActive && numOutputBuses_ > 0) {
            outBusActive_[0] = true;
        }
        for (st::int32 i = 0; i < numOutputBuses_; ++i) {
            if (!outBusActive_[i]) continue;
            const st::int32 chans = std::max<st::int32>(1, outBusChannels_[i]);
            outBusData_[i].assign(static_cast<std::size_t>(chans) * maxBlock_, 0.0f);
            outBusPtrs_[i].resize(static_cast<std::size_t>(chans));
            for (st::int32 c = 0; c < chans; ++c) {
                outBusPtrs_[i][c] = outBusData_[i].data() + static_cast<std::size_t>(c) * maxBlock_;
            }
            component_->activateBus(vst::kAudio, vst::kOutput, i, true);
        }

        const st::int32 eventBuses = component_->getBusCount(vst::kEvent, vst::kInput);
        for (st::int32 i = 0; i < eventBuses; ++i) {
            component_->activateBus(vst::kEvent, vst::kInput, i, true);
        }

        processData_.prepare(*component_, 0, vst::kSample32);
        inputParams_.setMaxParameters(kMaxParamQueues);

        if (component_->setActive(true) != st::kResultOk) return false;
        // Some plugins (e.g. LSP) return kNotImplemented from setProcessing even
        // though they process correctly, so its result is advisory.
        processor_->setProcessing(true);

        return true;
    }

    bool acceptsMidi() const override { return instrument_; }

    void processMidi(const ProcessContext& /*ctx*/, const MidiEvent* events, int count) override {
        if (!instrument_ || !processor_) return;
        for (int i = 0; i < count; ++i) {
            const MidiEvent& src = events[i];
            vst::Event event{};
            event.busIndex = 0;
            event.sampleOffset = src.sampleOffset;
            event.flags = vst::Event::kIsLive;
            if (src.type == MidiEvent::Type::NoteOn) {
                event.type = vst::Event::kNoteOnEvent;
                event.noteOn.channel = static_cast<st::int16>(src.channel);
                event.noteOn.pitch = static_cast<st::int16>(src.pitch);
                event.noteOn.velocity = src.velocity;
                event.noteOn.noteId = -1;
                event.noteOn.length = 0;
                event.noteOn.tuning = 0.0f;
            } else if (src.type == MidiEvent::Type::NoteOff) {
                event.type = vst::Event::kNoteOffEvent;
                event.noteOff.channel = static_cast<st::int16>(src.channel);
                event.noteOff.pitch = static_cast<st::int16>(src.pitch);
                event.noteOff.velocity = src.velocity;
                event.noteOff.noteId = -1;
                event.noteOff.tuning = 0.0f;
            } else if (src.type == MidiEvent::Type::ControlChange) {
                // VST3 has no native CC input, so legacy MIDI CC events carry it.
                event.type = vst::Event::kLegacyMIDICCOutEvent;
                event.midiCCOut.controlNumber = static_cast<st::uint8>(src.controller & 0xFF);
                event.midiCCOut.channel = static_cast<st::int8>(src.channel);
                event.midiCCOut.value = static_cast<st::int8>(src.value & 0x7F);
                event.midiCCOut.value2 = 0;
            } else if (src.type == MidiEvent::Type::PitchBend) {
                event.type = vst::Event::kLegacyMIDICCOutEvent;
                event.midiCCOut.controlNumber = static_cast<st::uint8>(vst::kPitchBend);
                event.midiCCOut.channel = static_cast<st::int8>(src.channel);
                event.midiCCOut.value = static_cast<st::int8>(src.value & 0x7F);       // LSB
                event.midiCCOut.value2 = static_cast<st::int8>((src.value >> 7) & 0x7F); // MSB
            } else {
                continue;
            }
            inputEvents_.addEvent(event);
        }
    }

    // Queues a note-off for every pitch on every channel. The caller must run
    // a process block afterwards to actually flush them to the plugin.
    void allNotesOff() override {
        if (!instrument_ || !processor_) return;
        for (int channel = 0; channel < 16; ++channel) {
            for (int pitch = 0; pitch < 128; ++pitch) {
                vst::Event event{};
                event.busIndex = 0;
                event.sampleOffset = 0;
                event.type = vst::Event::kNoteOffEvent;
                event.noteOff.channel = static_cast<st::int16>(channel);
                event.noteOff.pitch = static_cast<st::int16>(pitch);
                event.noteOff.velocity = 0.0f;
                event.noteOff.noteId = -1;
                if (inputEvents_.addEvent(event) != st::kResultOk) return;
            }
        }
    }

    bool hasEditor() const override { return controller_ != nullptr; }

    bool openEditor() override {
        if (!controller_) return false;
        if (!editor_) editor_ = createVst3Editor(controller_.get());
        const bool shown = editor_ && showVst3Editor(editor_);
        if (shown) editorOpen_ = true;
        return shown;
    }

    void closeEditor() override {
        if (editor_) hideVst3Editor(editor_);
        editorOpen_ = false;
    }

    bool isEditorOpen() const override { return editorOpen_; }

    // Services the plugin's Linux run-loop file descriptors (e.g. its editor
    // connection) and applies pending processor -> controller parameter updates,
    // both from the control thread's frame loop.
    void tickEditor() override {
        pollVst3EditorEvents();
        applyPendingControllerParams();
    }

    int latencySamples() const override {
        return processor_ ? static_cast<int>(processor_->getLatencySamples()) : 0;
    }

    std::vector<PluginParamInfo> parameters() const override {
        std::vector<PluginParamInfo> out;
        if (!controller_) return out;
        const st::int32 count = controller_->getParameterCount();
        for (st::int32 i = 0; i < count; ++i) {
            vst::ParameterInfo info{};
            if (controller_->getParameterInfo(i, info) != st::kResultOk) continue;
            if ((info.flags & vst::ParameterInfo::kCanAutomate) == 0) continue;
            if (info.flags & (vst::ParameterInfo::kIsReadOnly | vst::ParameterInfo::kIsHidden)) {
                continue;
            }
            PluginParamInfo param;
            param.id = info.id;
            param.name = utf16ToUtf8(info.title, 128);
            param.defaultValue = info.defaultNormalizedValue;
            out.push_back(std::move(param));
        }
        return out;
    }

    bool parameterValue(std::uint32_t id, double& normalized) const override {
        if (!controller_) return false;
        normalized = controller_->getParamNormalized(id);
        return true;
    }

    void setParameter(std::uint32_t id, double normalized) override {
        if (addInputParam(id, normalized)) {
            // Keep the editor's knobs in step with the automation.
            pendingControllerParams_.push({id, normalized});
        }
    }

    bool parameterText(std::uint32_t id, double normalized, std::string& out) const override {
        if (!controller_) return false;
        vst::String128 text{};
        if (controller_->getParamStringByValue(id, normalized, text) != st::kResultOk) {
            return false;
        }
        out = utf16ToUtf8(text, 128);
        return !out.empty();
    }

    bool lastTouchedParameter(std::uint32_t& id, std::uint64_t& serial) const override {
        serial = touch_.serial.load(std::memory_order_acquire);
        id = touch_.id.load(std::memory_order_relaxed);
        return serial != 0;
    }

    // Audio thread. Returns false when the preallocated queues are exhausted.
    bool addInputParam(std::uint32_t id, double normalized) {
        bool known = false;
        const st::int32 used = inputParams_.getParameterCount();
        for (st::int32 i = 0; i < used && !known; ++i) {
            vst::IParamValueQueue* queue = inputParams_.getParameterData(i);
            known = queue && queue->getParameterId() == id;
        }
        if (!known && used >= kMaxParamQueues) return false;
        st::int32 queueIndex = 0;
        vst::IParamValueQueue* queue = inputParams_.addParameterData(id, queueIndex);
        if (!queue) return false;
        st::int32 pointIndex = 0;
        queue->addPoint(0, normalized, pointIndex);
        return true;
    }

    bool getState(std::vector<std::uint8_t>& out) const override {
        if (!component_) return false;

        MemoryStream componentStream;
        if (component_->getState(&componentStream) != st::kResultOk) return false;

        std::vector<std::uint8_t> controllerState;
        if (controller_) {
            MemoryStream controllerStream;
            if (controller_->getState(&controllerStream) == st::kResultOk) {
                controllerState = controllerStream.data_;
            }
        }

        const std::uint32_t componentSize =
            static_cast<std::uint32_t>(componentStream.data_.size());
        out.clear();
        out.reserve(4 + componentStream.data_.size() + controllerState.size());
        for (int i = 0; i < 4; ++i) out.push_back((componentSize >> (8 * i)) & 0xFF);
        out.insert(out.end(), componentStream.data_.begin(), componentStream.data_.end());
        out.insert(out.end(), controllerState.begin(), controllerState.end());
        return true;
    }

    bool setState(const std::vector<std::uint8_t>& data) override {
        if (!component_ || data.size() < 4) return false;
        const std::uint32_t componentSize = static_cast<std::uint32_t>(data[0]) |
                                            (static_cast<std::uint32_t>(data[1]) << 8) |
                                            (static_cast<std::uint32_t>(data[2]) << 16) |
                                            (static_cast<std::uint32_t>(data[3]) << 24);
        if (4u + componentSize > data.size()) return false;

        const auto componentBegin = data.begin() + 4;
        const auto componentEnd = componentBegin + componentSize;

        MemoryStream componentStream;
        componentStream.data_.assign(componentBegin, componentEnd);
        if (component_->setState(&componentStream) != st::kResultOk) return false;

        if (controller_) {
            MemoryStream syncStream;
            syncStream.data_.assign(componentBegin, componentEnd);
            controller_->setComponentState(&syncStream);

            if (componentEnd != data.end()) {
                MemoryStream controllerStream;
                controllerStream.data_.assign(componentEnd, data.end());
                controller_->setState(&controllerStream);
            }
        }
        return true;
    }

    void prepare(double sampleRate, int blockSize) override {
        if (!processor_) return;
        processor_->setProcessing(false);
        vst::ProcessSetup setup{};
        setup.processMode = vst::kRealtime;
        setup.symbolicSampleSize = vst::kSample32;
        setup.maxSamplesPerBlock = blockSize;
        setup.sampleRate = sampleRate;
        processor_->setupProcessing(setup);
        processor_->setProcessing(true);
    }

    void process(const ProcessContext& ctx, float* const* channels, int numChannels,
                 int numFrames) override {
        if (!processor_ || numFrames <= 0) return;

        float* inputBuffers[2] = {channels[0], numChannels > 1 ? channels[1] : channels[0]};
        for (st::int32 i = 0; i < processData_.numInputs; ++i) {
            processData_.setChannelBuffers(vst::kInput, i, inputBuffers, 2);
        }
        for (st::int32 i = 0; i < processData_.numOutputs; ++i) {
            const bool active =
                i < static_cast<st::int32>(outBusActive_.size()) && outBusActive_[i];
            if (active && !outBusPtrs_[i].empty()) {
                std::fill(outBusData_[i].begin(), outBusData_[i].end(), 0.0f);
                processData_.setChannelBuffers(vst::kOutput, i, outBusPtrs_[i].data(),
                                               static_cast<st::int32>(outBusPtrs_[i].size()));
            } else {
                processData_.setChannelBuffers(vst::kOutput, i, static_cast<float*>(nullptr));
            }
        }

        PendingParamChange guiChanges[64];
        for (int n; (n = guiParamChanges_.pop(guiChanges, 64)) > 0;) {
            for (int i = 0; i < n; ++i) addInputParam(guiChanges[i].id, guiChanges[i].value);
        }

        processData_.numSamples = numFrames;
        processData_.symbolicSampleSize = vst::kSample32;
        processData_.processMode = vst::kRealtime;
        processData_.inputParameterChanges = &inputParams_;
        processData_.outputParameterChanges = &outputParams_;
        processData_.inputEvents = &inputEvents_;
        processData_.outputEvents = &outputEvents_;

        processData_.processContext = &processContext_;
        vst::ProcessContext& pc = processContext_;
        pc = vst::ProcessContext{};
        pc.sampleRate = ctx.sampleRate;
        pc.projectTimeSamples = static_cast<vst::TSamples>(ctx.samplePosition);
        pc.continousTimeSamples = static_cast<vst::TSamples>(ctx.samplePosition);
        pc.tempo = ctx.tempo;
        pc.timeSigNumerator = ctx.timeSigNumerator;
        pc.timeSigDenominator = ctx.timeSigDenominator;
        pc.projectTimeMusic = ctx.positionBeats;
        pc.barPositionMusic = ctx.barStartBeats;
        // Plugins must ignore any field whose valid flag is clear, so without
        // these a tempo-synced plugin sees no tempo or song position at all.
        pc.state = vst::ProcessContext::kTempoValid | vst::ProcessContext::kTimeSigValid |
                   vst::ProcessContext::kProjectTimeMusicValid |
                   vst::ProcessContext::kBarPositionValid | vst::ProcessContext::kContTimeValid;
        if (ctx.playing) pc.state |= vst::ProcessContext::kPlaying;
        if (ctx.looping) {
            pc.state |= vst::ProcessContext::kCycleActive | vst::ProcessContext::kCycleValid;
            pc.cycleStartMusic = ctx.loopStartBeats;
            pc.cycleEndMusic = ctx.loopEndBeats;
        }

        processor_->process(processData_);

        // Mix the plugin's active output buses into the track buffer. Bus 0 is
        // the main output; any extra (aux) buses are folded in.
        std::fill(channels[0], channels[0] + numFrames, 0.0f);
        if (numChannels > 1) std::fill(channels[1], channels[1] + numFrames, 0.0f);
        for (st::int32 i = 0; i < processData_.numOutputs; ++i) {
            const bool active =
                i < static_cast<st::int32>(outBusActive_.size()) && outBusActive_[i];
            if (!active || outBusData_[i].empty()) continue;
            const float* data = outBusData_[i].data();
            const bool stereo = outBusChannels_[i] > 1;
            for (int f = 0; f < numFrames; ++f) channels[0][f] += data[f];
            if (numChannels > 1) {
                const float* right = stereo ? data + maxBlock_ : data;
                for (int f = 0; f < numFrames; ++f) channels[1][f] += right[f];
            }
        }

        const st::int32 queueCount = outputParams_.getParameterCount();
        for (st::int32 q = 0; q < queueCount; ++q) {
            vst::IParamValueQueue* queue = outputParams_.getParameterData(q);
            if (!queue || queue->getPointCount() <= 0) continue;
            vst::ParamValue value = 0.0;
            st::int32 sampleOffset = 0;
            queue->getPoint(0, sampleOffset, value);
            // Never touch the edit controller from the audio thread: defer to
            // the control thread (see applyPendingControllerParams).
            pendingControllerParams_.push({queue->getParameterId(), value});
        }
        inputParams_.clearQueue();
        outputParams_.clearQueue();
        inputEvents_.clear();
        outputEvents_.clear();
    }

private:
    // Drains processor-originated parameter updates on the control thread,
    // coalescing to the latest value per parameter so a chatty plugin cannot
    // flood the controller/GUI.
    void applyPendingControllerParams() {
        if (!controller_) return;

        PendingParamChange buffer[256];
        std::unordered_map<vst::ParamID, vst::ParamValue> latest;
        for (;;) {
            const int count = pendingControllerParams_.pop(buffer, 256);
            if (count <= 0) break;
            for (int i = 0; i < count; ++i) latest[buffer[i].id] = buffer[i].value;
        }
        for (const auto& entry : latest) {
            controller_->setParamNormalized(entry.first, entry.second);
        }
    }

    VST3::Hosting::Module::Ptr module_;
    bool instrument_ = false;
    vst::HostApplication hostApp_;
    st::IPtr<vst::IComponent> component_;
    st::IPtr<vst::IEditController> controller_;
    st::IPtr<vst::IAudioProcessor> processor_;
    st::IPtr<vst::ConnectionProxy> componentCP_;
    st::IPtr<vst::ConnectionProxy> controllerCP_;
    st::IPtr<ComponentHandler> handler_;
    Vst3Editor* editor_ = nullptr;
    bool editorOpen_ = false;
    vst::HostProcessData processData_;
    st::int32 numOutputBuses_ = 0;
    int maxBlock_ = 4096;
    std::vector<std::vector<float>> outBusData_;
    std::vector<std::vector<float*>> outBusPtrs_;
    std::vector<st::int32> outBusChannels_;
    std::vector<bool> outBusActive_;
    vst::ProcessContext processContext_;
    vst::ParameterChanges inputParams_;
    vst::ParameterChanges outputParams_;
    vst::EventList inputEvents_{2048};
    vst::EventList outputEvents_;
    // Audio thread -> control thread. Bounded; drops (stale) on overflow.
    SpscQueue<PendingParamChange, 2048> pendingControllerParams_;
    // Control thread (plugin editor) -> audio thread.
    GuiParamQueue guiParamChanges_;
    ParamTouch touch_;
};

} // namespace

std::unique_ptr<AudioNode> createVst3PluginInstance(std::shared_ptr<VST3::Hosting::Module> module,
                                                    const std::string& classUid, double sampleRate,
                                                    int maxBlockSize, bool isInstrument) {
    auto instance = std::make_unique<Vst3Instance>();
    if (!instance->initialize(module, classUid, sampleRate, maxBlockSize, isInstrument)) {
        return nullptr;
    }
    return instance;
}

} // namespace mxr
