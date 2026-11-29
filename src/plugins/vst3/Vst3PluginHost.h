#pragma once

#include <vector>

#include "engine/PluginHost.h"

namespace mxr {

class Vst3PluginHost : public PluginHost {
public:
    void scan() override;
    const std::vector<PluginInfo>& plugins() const override;

private:
    std::vector<PluginInfo> plugins_;
};

} // namespace mxr
