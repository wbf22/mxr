#pragma once

#include <memory>
#include <string>

#include "clap/clap.h"

namespace mxr {

// Owns a loaded CLAP shared object / bundle and its entry point. The DSO stays
// mapped for the lifetime of the module; plugin instances hold a shared_ptr to
// keep it alive.
class ClapModule {
public:
    ClapModule() = default;
    ~ClapModule();

    ClapModule(const ClapModule&) = delete;
    ClapModule& operator=(const ClapModule&) = delete;

    static std::shared_ptr<ClapModule> load(const std::string& path);

    const clap_plugin_factory_t* factory() const { return factory_; }
    const std::string& path() const { return path_; }

private:
    void* handle_ = nullptr;
    const clap_plugin_entry_t* entry_ = nullptr;
    const clap_plugin_factory_t* factory_ = nullptr;
    std::string path_;
    bool initialized_ = false;
};

} // namespace mxr
