#include "plugins/vst3/Vst3PluginInstance.h"

#include <cstdint>
#include <string>
#include <utility>

#include "engine/AudioNode.h"
#include "plugins/vst3/Vst3Editor.h"
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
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

class ComponentHandler : public st::U::Implements<st::U::Directly<vst::IComponentHandler>> {
public:
    st::tresult PLUGIN_API beginEdit(vst::ParamID) SMTG_OVERRIDE { return st::kResultOk; }
    st::tresult PLUGIN_API performEdit(vst::ParamID, vst::ParamValue) SMTG_OVERRIDE {
        return st::kResultOk;
    }
    st::tresult PLUGIN_API endEdit(vst::ParamID) SMTG_OVERRIDE { return st::kResultOk; }
    st::tresult PLUGIN_API restartComponent(st::int32) SMTG_OVERRIDE { return st::kResultOk; }
};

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

        const VST3::Hosting::PluginFactory& factory = module_->getFactory();
        factory.setHostContext(&hostApp_);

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

        handler_ = st::owned(new ComponentHandler());
        controller_->setComponentHandler(handler_.get());

        processor_ = st::U::cast<vst::IAudioProcessor>(component_);
        if (!processor_) return false;

        vst::ProcessSetup setup{};
        setup.processMode = vst::kRealtime;
        setup.symbolicSampleSize = vst::kSample32;
        setup.maxSamplesPerBlock = maxBlockSize;
        setup.sampleRate = sampleRate;
        if (processor_->setupProcessing(setup) != st::kResultOk) return false;

        const st::int32 inputBuses = component_->getBusCount(vst::kAudio, vst::kInput);
        for (st::int32 i = 0; i < inputBuses; ++i) {
            component_->activateBus(vst::kAudio, vst::kInput, i, true);
        }
        const st::int32 outputBuses = component_->getBusCount(vst::kAudio, vst::kOutput);
        for (st::int32 i = 0; i < outputBuses; ++i) {
            component_->activateBus(vst::kAudio, vst::kOutput, i, true);
        }
        const st::int32 eventBuses = component_->getBusCount(vst::kEvent, vst::kInput);
        for (st::int32 i = 0; i < eventBuses; ++i) {
            component_->activateBus(vst::kEvent, vst::kInput, i, true);
        }

        processData_.prepare(*component_, 0, vst::kSample32);

        if (component_->setActive(true) != st::kResultOk) return false;
        if (processor_->setProcessing(true) != st::kResultOk) return false;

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
            } else {
                event.type = vst::Event::kNoteOffEvent;
                event.noteOff.channel = static_cast<st::int16>(src.channel);
                event.noteOff.pitch = static_cast<st::int16>(src.pitch);
                event.noteOff.velocity = src.velocity;
                event.noteOff.noteId = -1;
                event.noteOff.tuning = 0.0f;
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
        return editor_ && showVst3Editor(editor_);
    }

    void closeEditor() override {
        if (editor_) hideVst3Editor(editor_);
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

        float* buffers[2] = {channels[0], numChannels > 1 ? channels[1] : channels[0]};
        for (st::int32 i = 0; i < processData_.numInputs; ++i) {
            processData_.setChannelBuffers(vst::kInput, i, buffers, 2);
        }
        for (st::int32 i = 0; i < processData_.numOutputs; ++i) {
            processData_.setChannelBuffers(vst::kOutput, i, buffers, 2);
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
        pc.timeSigNumerator = 4;
        pc.timeSigDenominator = 4;
        pc.state = ctx.playing ? vst::ProcessContext::kPlaying : 0;

        processor_->process(processData_);

        const st::int32 queueCount = outputParams_.getParameterCount();
        for (st::int32 q = 0; q < queueCount; ++q) {
            vst::IParamValueQueue* queue = outputParams_.getParameterData(q);
            if (!queue || queue->getPointCount() <= 0) continue;
            vst::ParamValue value = 0.0;
            st::int32 sampleOffset = 0;
            queue->getPoint(0, sampleOffset, value);
            controller_->setParamNormalized(queue->getParameterId(), value);
        }
        inputParams_.clearQueue();
        outputParams_.clearQueue();
        inputEvents_.clear();
        outputEvents_.clear();
    }

private:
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
    vst::HostProcessData processData_;
    vst::ProcessContext processContext_;
    vst::ParameterChanges inputParams_;
    vst::ParameterChanges outputParams_;
    vst::EventList inputEvents_{2048};
    vst::EventList outputEvents_;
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
