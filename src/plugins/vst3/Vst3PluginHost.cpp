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
        bool hasEffects = false;
        for (const VST3::Hosting::ClassInfo& cls : factory.classInfos()) {
            if (cls.category() != kVstAudioEffectClass) continue;

            const std::string uid = cls.ID().toString();
            if (!seen.insert(path + "#" + uid).second) continue;

            PluginInfo info;
            info.id = "vst3:" + uid;
            info.uid = uid;
            info.name = cls.name();
            info.vendor = cls.vendor();
            info.format = "VST3";
            info.path = path;
            plugins_.push_back(std::move(info));
            hasEffects = true;
        }

        if (hasEffects) {
            modules_[path] = std::move(module);
        }
    }
}

const std::vector<PluginInfo>& Vst3PluginHost::plugins() const { return plugins_; }

std::unique_ptr<AudioNode> Vst3PluginHost::createInstance(const PluginInfo& info, double sampleRate,
                                                          int maxBlockSize) {
    auto it = modules_.find(info.path);
    if (it == modules_.end()) return nullptr;
    return createVst3PluginInstance(it->second, info.uid, sampleRate, maxBlockSize);
}

} // namespace mxr
