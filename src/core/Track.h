#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/Param.h"

namespace mxr {

using TrackId = std::uint64_t;
using ClipId = std::uint64_t;

enum class ClipType { Audio, Midi };

struct Clip {
    ClipId id = 0;
    ClipType type = ClipType::Audio;
    std::string name = "Clip";
    std::string source;
    double startBeats = 0.0;
    double lengthBeats = 4.0;
};

struct Track {
    TrackId id = 0;
    std::string name;
    ParamId volumeParam = kInvalidParamId;
    std::vector<Clip> clips;
};

} // namespace mxr
