#pragma once

#include <memory>
#include <string>

namespace mxr {

class AudioNode;
class ClapModule;

std::unique_ptr<AudioNode> createClapPluginInstance(std::shared_ptr<ClapModule> module,
                                                    const std::string& pluginId, double sampleRate,
                                                    int maxBlockSize, bool isInstrument);

} // namespace mxr
