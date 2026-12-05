#include "ui/AssetPaths.h"

#include <cstdlib>
#include <filesystem>
#include <system_error>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace mxr {
namespace {

namespace fs = std::filesystem;

constexpr const char* kDefaultAssetDir = MXR_ASSET_DIR;
constexpr const char* kDefaultFontDir = MXR_FONT_DIR;

std::string executableDirectory() {
#if defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) != 0) return {};
    std::error_code error;
    const fs::path real = fs::canonical(buffer, error);
    return (error ? fs::path(buffer) : real).parent_path().string();
#elif defined(__linux__)
    char buffer[4096];
    const ssize_t length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0) return {};
    buffer[length] = '\0';
    return fs::path(buffer).parent_path().string();
#else
    return {};
#endif
}

bool hasAssets(const fs::path& directory) {
    std::error_code error;
    return fs::exists(directory / "main.rml", error);
}

std::string resolveAssetDirectory() {
    if (const char* override_dir = std::getenv("MXR_ASSET_DIR")) {
        if (hasAssets(override_dir)) return override_dir;
    }

    const std::string executable = executableDirectory();
    if (!executable.empty()) {
        const fs::path base = executable;
        const fs::path candidates[] = {
            base / ".." / "share" / "mxr",             // POSIX install
            base / ".." / "Resources",                 // macOS bundle
            base / ".." / "Resources" / "mxr",
            base / ".." / ".." / "share" / "mxr",
        };
        for (const fs::path& candidate : candidates) {
            std::error_code error;
            const fs::path resolved = fs::weakly_canonical(candidate, error);
            if (!error && hasAssets(resolved)) return resolved.string();
        }
    }

    if (hasAssets(kDefaultAssetDir)) return kDefaultAssetDir;
    return kDefaultAssetDir;
}

std::string resolveFontDirectory() {
    const fs::path assets = resolveAssetDirectory();
    std::error_code error;
    if (fs::exists(assets / "LatoLatin-Regular.ttf", error)) return assets.string();
    if (const char* override_dir = std::getenv("MXR_FONT_DIR")) return override_dir;
    return kDefaultFontDir;
}

}  // namespace

const std::string& assetDirectory() {
    static const std::string directory = resolveAssetDirectory();
    return directory;
}

const std::string& fontDirectory() {
    static const std::string directory = resolveFontDirectory();
    return directory;
}

}  // namespace mxr
