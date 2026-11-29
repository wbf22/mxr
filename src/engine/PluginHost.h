#pragma once

#include <string>
#include <vector>

namespace mxr {

struct PluginInfo {
    std::string id;
    std::string name;
    std::string vendor;
    std::string format;
    std::string path;
    std::string uid;
};

class PluginHost {
public:
    virtual ~PluginHost() = default;

    virtual void scan() = 0;
    virtual const std::vector<PluginInfo>& plugins() const = 0;
};

} // namespace mxr
