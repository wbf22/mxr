#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/PluginHost.h"

namespace VST3::Hosting {
class Module;
}

namespace mxr {

class Vst3PluginHost : public PluginHost {
public:
    Vst3PluginHost();
    ~Vst3PluginHost() override;

    void scan() override;
    const std::vector<PluginInfo>& plugins() const override;
    std::unique_ptr<AudioNode> createInstance(const PluginInfo& info, double sampleRate,
                                              int maxBlockSize) override;

private:
    std::vector<PluginInfo> plugins_;
    std::map<std::string, std::shared_ptr<VST3::Hosting::Module>> modules_;
};

} // namespace mxr
