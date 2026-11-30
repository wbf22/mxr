#pragma once

#include <memory>
#include <string>

namespace VST3::Hosting {
class Module;
}

namespace mxr {

class AudioNode;

std::unique_ptr<AudioNode> createVst3PluginInstance(std::shared_ptr<VST3::Hosting::Module> module,
                                                    const std::string& classUid, double sampleRate,
                                                    int maxBlockSize, bool isInstrument);

} // namespace mxr
