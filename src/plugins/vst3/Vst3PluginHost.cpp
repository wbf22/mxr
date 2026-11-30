#include "plugins/vst3/Vst3PluginHost.h"

#include <set>
#include <string>

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "plugins/vst3/Vst3PluginInstance.h"
#include "public.sdk/source/vst/hosting/module.h"

namespace mxr {

Vst3PluginHost::Vst3PluginHost() = default;

Vst3PluginHost::~Vst3PluginHost() = default;

void Vst3PluginHost::scan() {
    plugins_.clear();
    modules_.clear();
    std::set<std::string> seen;

    for (const std::string& path : VST3::Hosting::Module::getModulePaths()) {
        std::string error;
        VST3::Hosting::Module::Ptr module = VST3::Hosting::Module::create(path, error);
        if (!module) continue;

        const VST3::Hosting::PluginFactory& factory = module->getFactory();
        bool hasUsable = false;
        for (const VST3::Hosting::ClassInfo& cls : factory.classInfos()) {
            const std::string& category = cls.category();
            // VST3 reports "Audio Module Class" as the category for both effects
            // and instruments; the instrument/effect split lives in the primary
            // subcategory (e.g. "Instrument|Synth" vs "Fx|Reverb").
            const VST3::Hosting::ClassInfo::SubCategories& subCategories = cls.subCategories();
            const bool isInstrument = subCategories.empty()
                                          ? category.find("Instrument") != std::string::npos
                                          : subCategories.front() == "Instrument";
            if (category != kVstAudioEffectClass && !isInstrument) continue;

            // Dedup by class UID: the same bundle can be installed in both the
            // user and system VST3 folders, yielding identical classes.
            const std::string uid = cls.ID().toString();
            if (!seen.insert(uid).second) continue;

            PluginInfo info;
            info.id = "vst3:" + uid;
            info.uid = uid;
            info.name = cls.name();
            info.vendor = cls.vendor();
            info.format = "VST3";
            info.path = path;
            info.isInstrument = isInstrument;
            plugins_.push_back(std::move(info));
            hasUsable = true;
        }

        if (hasUsable) {
            modules_[path] = std::move(module);
        }
    }
}

const std::vector<PluginInfo>& Vst3PluginHost::plugins() const { return plugins_; }

std::unique_ptr<AudioNode> Vst3PluginHost::createInstance(const PluginInfo& info, double sampleRate,
                                                          int maxBlockSize) {
    auto it = modules_.find(info.path);
    if (it == modules_.end()) return nullptr;
    return createVst3PluginInstance(it->second, info.uid, sampleRate, maxBlockSize,
                                    info.isInstrument);
}

} // namespace mxr
