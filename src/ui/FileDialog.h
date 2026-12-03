#pragma once

#include <string>

namespace mxr {

// Shows a native "choose a folder" dialog. Returns an empty string if the user
// cancels or if no native dialog is available on this platform.
std::string pickFolder();

// Shows a native "save file" dialog pre-filled with `default_path`. Returns an
// empty string if the user cancels or if no native dialog is available on this
// platform.
std::string pickSaveFile(const std::string& default_path);

} // namespace mxr
