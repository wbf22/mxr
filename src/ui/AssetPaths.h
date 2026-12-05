#pragma once

#include <string>

namespace mxr {

// Directory holding main.rml / main.rcss, resolved at runtime so the same
// binary works from a dev build tree and from an installed location.
const std::string& assetDirectory();

// Directory holding the bundled Lato fonts.
const std::string& fontDirectory();

}  // namespace mxr
