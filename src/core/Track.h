#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/Param.h"

namespace mxr {

using TrackId = std::uint64_t;
using ClipId = std::uint64_t;

enum class ClipType { Audio, Midi };

struct MidiNote {
    std::uint64_t id = 0;
    int pitch = 60;
    double startBeats = 0.0;
    double lengthBeats = 0.25;
    float velocity = 1.0f;
};

struct Clip {
    ClipId id = 0;
    ClipType type = ClipType::Audio;
    std::string name = "Clip";
    std::string source;
    double startBeats = 0.0;
    double lengthBeats = 4.0;
    std::vector<MidiNote> notes;
};

struct PluginSlot {
    std::uint64_t id = 0;
    std::string pluginId;
    std::string name;
    std::string path;
    std::string uid;
};

struct Track {
    TrackId id = 0;
    std::string name;
    ParamId volumeParam = kInvalidParamId;
    std::vector<Clip> clips;
    std::optional<PluginSlot> instrument;
    std::vector<PluginSlot> inserts;
};

} // namespace mxr
