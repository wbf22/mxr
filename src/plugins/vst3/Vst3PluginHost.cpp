#include "plugins/vst3/Vst3PluginHost.h"

#include <set>
#include <string>

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "public.sdk/source/vst/hosting/module.h"

namespace mxr {

void Vst3PluginHost::scan() {
    plugins_.clear();
    std::set<std::string> seen;

    for (const std::string& path : VST3::Hosting::Module::getModulePaths()) {
        std::string error;
        VST3::Hosting::Module::Ptr module = VST3::Hosting::Module::create(path, error);
        if (!module) continue;

        const VST3::Hosting::PluginFactory& factory = module->getFactory();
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
        }
    }
}

const std::vector<PluginInfo>& Vst3PluginHost::plugins() const { return plugins_; }

} // namespace mxr
