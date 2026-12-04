#include "plugins/clap/ClapModule.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace mxr {

ClapModule::~ClapModule() {
    if (entry_ && initialized_) {
        entry_->deinit();
    }
#ifdef _WIN32
    if (handle_) FreeLibrary(static_cast<HMODULE>(handle_));
#else
    if (handle_) dlclose(handle_);
#endif
}

std::shared_ptr<ClapModule> ClapModule::load(const std::string& path) {
    auto module = std::make_shared<ClapModule>();

#ifdef _WIN32
    module->handle_ = LoadLibraryA(path.c_str());
    if (!module->handle_) return nullptr;
    module->entry_ = reinterpret_cast<const clap_plugin_entry_t*>(
        GetProcAddress(static_cast<HMODULE>(module->handle_), "clap_entry"));
#else
    module->handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!module->handle_) return nullptr;
    module->entry_ = reinterpret_cast<const clap_plugin_entry_t*>(
        dlsym(module->handle_, "clap_entry"));
#endif

    if (!module->entry_) return nullptr;
    if (!clap_version_is_compatible(module->entry_->clap_version)) return nullptr;
    if (!module->entry_->init(path.c_str())) return nullptr;
    module->initialized_ = true;

    module->factory_ = static_cast<const clap_plugin_factory_t*>(
        module->entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!module->factory_) return nullptr;

    module->path_ = path;
    return module;
}

} // namespace mxr
