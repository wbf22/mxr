#include "plugins/clap/ClapPluginHost.h"

#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>

#include "plugins/clap/ClapModule.h"
#include "plugins/clap/ClapPluginInstance.h"

namespace fs = std::filesystem;

namespace mxr {
namespace {

bool hasFeature(const clap_plugin_descriptor_t* desc, const char* feature) {
    if (!desc || !desc->features) return false;
    for (const char* const* f = desc->features; *f; ++f) {
        if (std::string(*f) == feature) return true;
    }
    return false;
}

void appendPathList(std::vector<std::string>& out, const char* value, char separator) {
    if (!value || !*value) return;
    std::string list(value);
    std::size_t start = 0;
    while (start <= list.size()) {
        std::size_t end = list.find(separator, start);
        if (end == std::string::npos) end = list.size();
        if (end > start) out.push_back(list.substr(start, end - start));
        start = end + 1;
    }
}

std::vector<std::string> clapSearchPaths() {
    std::vector<std::string> paths;

    const char* home = std::getenv("HOME");
#ifdef _WIN32
    appendPathList(paths, std::getenv("CLAP_PATH"), ';');
    const char* common = std::getenv("COMMONPROGRAMFILES");
    const char* local = std::getenv("LOCALAPPDATA");
    if (common) paths.push_back(std::string(common) + "/CLAP");
    if (local) paths.push_back(std::string(local) + "/Programs/Common/CLAP");
#elif defined(__APPLE__)
    appendPathList(paths, std::getenv("CLAP_PATH"), ':');
    if (home) paths.push_back(std::string(home) + "/Library/Audio/Plug-Ins/CLAP");
    paths.push_back("/Library/Audio/Plug-Ins/CLAP");
#else
    appendPathList(paths, std::getenv("CLAP_PATH"), ':');
    if (home) paths.push_back(std::string(home) + "/.clap");
    paths.push_back("/usr/lib/clap");
    paths.push_back("/usr/local/lib/clap");
#endif

    std::vector<std::string> unique;
    std::set<std::string> seen;
    for (const std::string& path : paths) {
        std::error_code ec;
        fs::path canonical = fs::weakly_canonical(path, ec);
        const std::string key = ec ? path : canonical.string();
        if (seen.insert(key).second) unique.push_back(path);
    }
    return unique;
}

std::vector<std::string> findCandidates(const std::vector<std::string>& roots) {
    std::vector<std::string> candidates;
    std::set<std::string> seen;

    for (const std::string& root : roots) {
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;

        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
             it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            const fs::directory_entry& entry = *it;
            if (entry.path().extension() != ".clap") continue;

            if (entry.is_directory(ec)) {
                // macOS bundles are directories; don't descend looking for more.
                it.disable_recursion_pending();
            }

            std::error_code canonEc;
            const fs::path canonical = fs::weakly_canonical(entry.path(), canonEc);
            const std::string key = canonEc ? entry.path().string() : canonical.string();
            if (seen.insert(key).second) candidates.push_back(entry.path().string());
        }
    }
    return candidates;
}

} // namespace

ClapPluginHost::ClapPluginHost() = default;

ClapPluginHost::~ClapPluginHost() = default;

std::shared_ptr<ClapModule> ClapPluginHost::moduleFor(const std::string& path) {
    auto it = modules_.find(path);
    if (it != modules_.end()) return it->second;

    std::shared_ptr<ClapModule> module = ClapModule::load(path);
    if (!module) return nullptr;
    modules_[path] = module;
    return module;
}

void ClapPluginHost::scan() {
    plugins_.clear();

    std::set<std::string> seen;
    for (const std::string& path : findCandidates(clapSearchPaths())) {
        std::shared_ptr<ClapModule> module = moduleFor(path);
        if (!module) continue;

        const clap_plugin_factory_t* factory = module->factory();
        const std::uint32_t count = factory->get_plugin_count(factory);
        for (std::uint32_t i = 0; i < count; ++i) {
            const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, i);
            if (!desc || !desc->id) continue;

            const bool isInstrument = hasFeature(desc, CLAP_PLUGIN_FEATURE_INSTRUMENT) ||
                                      hasFeature(desc, CLAP_PLUGIN_FEATURE_SYNTHESIZER) ||
                                      hasFeature(desc, CLAP_PLUGIN_FEATURE_SAMPLER) ||
                                      hasFeature(desc, CLAP_PLUGIN_FEATURE_DRUM) ||
                                      hasFeature(desc, CLAP_PLUGIN_FEATURE_DRUM_MACHINE);
            const bool isEffect = hasFeature(desc, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
            if (!isInstrument && !isEffect) continue;

            const std::string uid = desc->id;
            if (!seen.insert(uid).second) continue;

            PluginInfo info;
            info.id = "clap:" + uid;
            info.uid = uid;
            info.name = desc->name ? desc->name : uid;
            info.vendor = desc->vendor ? desc->vendor : "";
            info.format = "CLAP";
            info.path = path;
            info.isInstrument = isInstrument;
            plugins_.push_back(std::move(info));
        }
    }
}

const std::vector<PluginInfo>& ClapPluginHost::plugins() const { return plugins_; }

std::unique_ptr<AudioNode> ClapPluginHost::createInstance(const PluginInfo& info, double sampleRate,
                                                          int maxBlockSize) {
    std::shared_ptr<ClapModule> module = moduleFor(info.path);
    if (!module) return nullptr;
    return createClapPluginInstance(module, info.uid, sampleRate, maxBlockSize, info.isInstrument);
}

} // namespace mxr
