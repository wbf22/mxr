#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/Automation.h"
#include "core/Param.h"

namespace mxr {

using TrackId = std::uint64_t;
using ClipId = std::uint64_t;

// Reserved id for the project's master bus. It is never returned by
// Project::tracks(); reach it through Project::master()/findTrack(). Audio from
// every track is summed through the master's insert chain and volume.
inline constexpr TrackId kMasterTrackId = ~TrackId{0};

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
    // For audio clips: how far into the source the visible window begins (in
    // seconds). Trimming the left edge increases this so the audio content stays
    // at its original position in the timeline.
    double offsetSeconds = 0.0;
    std::vector<MidiNote> notes;
};

// Mirrors one plugin parameter as a project Param (normalized 0..1) so it can
// be automated like any other. Created on demand when a lane first targets it.
struct PluginParamBinding {
    std::uint32_t pluginParamId = 0;
    ParamId param = kInvalidParamId;
};

struct PluginSlot {
    std::uint64_t id = 0;
    std::string pluginId;
    std::string name;
    std::string path;
    std::string uid;
    // Serialized plugin state to apply when the engine first creates the
    // instance for this slot. Empty for ordinary slots; populated when a track
    // is duplicated so the copy starts from the same preset rather than the
    // plugin's default.
    std::vector<std::uint8_t> state;
    std::vector<PluginParamBinding> paramBindings;
    // Bool Param: 1 processes the plugin, 0 bypasses it. Created when the slot
    // is first added to a track (see Project::ensurePluginEnabledParam).
    ParamId enabledParam = kInvalidParamId;
};

struct Track {
    TrackId id = 0;
    std::string name;
    // Index into the UI's ROYGBIV track palette. 0..kTrackColorCount-1.
    int color = 0;
    ParamId volumeParam = kInvalidParamId;
    ParamId panParam = kInvalidParamId;  // -1 (left) .. 1 (right)
    ParamId muteParam = kInvalidParamId;
    ParamId soloParam = kInvalidParamId;
    // Where this track's post-fader output is sent. kMasterTrackId (the default)
    // sums straight into the master bus; any other track id routes into that
    // track's input, so its inserts process the upstream audio before it is
    // forwarded on. The graph must stay acyclic.
    TrackId output = kMasterTrackId;
    std::vector<Clip> clips;
    // Automation strips shown under the clips, one per automatable target.
    std::vector<AutomationClip> automation;
    std::optional<PluginSlot> instrument;
    std::vector<PluginSlot> inserts;
};

inline constexpr int kTrackColorCount = 12;

// The instrument or insert on `track` whose binding owns `param`, or null.
inline const PluginSlot* findPluginParamOwner(const Track& track, ParamId param,
                                              std::uint32_t* pluginParamId = nullptr) {
    auto owns = [&](const PluginSlot& slot) {
        for (const PluginParamBinding& binding : slot.paramBindings) {
            if (binding.param == param) {
                if (pluginParamId) *pluginParamId = binding.pluginParamId;
                return true;
            }
        }
        return false;
    };
    if (param == kInvalidParamId) return nullptr;
    if (track.instrument && owns(*track.instrument)) return &*track.instrument;
    for (const PluginSlot& slot : track.inserts) {
        if (owns(slot)) return &slot;
    }
    return nullptr;
}

} // namespace mxr
