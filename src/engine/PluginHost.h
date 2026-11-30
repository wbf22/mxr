#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/AudioNode.h"

namespace mxr {

struct PluginInfo {
    std::string id;
    std::string name;
    std::string vendor;
    std::string format;
    std::string path;
    std::string uid;
    bool isInstrument = false;
};

class PluginHost {
public:
    virtual ~PluginHost() = default;

    virtual void scan() = 0;
    virtual const std::vector<PluginInfo>& plugins() const = 0;

    virtual std::unique_ptr<AudioNode> createInstance(const PluginInfo& info, double sampleRate,
                                                      int maxBlockSize) = 0;
};

} // namespace mxr
