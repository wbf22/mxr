#pragma once

#include <string>

namespace mxr {

// Shows a native "choose a folder" dialog. Returns an empty string if the user
// cancels or if no native dialog is available on this platform.
std::string pickFolder();

} // namespace mxr
