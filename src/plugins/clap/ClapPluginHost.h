#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/PluginHost.h"

namespace mxr {

class ClapModule;

class ClapPluginHost : public PluginHost {
public:
    ClapPluginHost();
    ~ClapPluginHost() override;

    void scan() override;
    const std::vector<PluginInfo>& plugins() const override;
    std::unique_ptr<AudioNode> createInstance(const PluginInfo& info, double sampleRate,
                                              int maxBlockSize) override;

private:
    std::shared_ptr<ClapModule> moduleFor(const std::string& path);

    std::vector<PluginInfo> plugins_;
    std::map<std::string, std::shared_ptr<ClapModule>> modules_;
};

} // namespace mxr
