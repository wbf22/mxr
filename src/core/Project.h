#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "core/ParameterStore.h"
#include "core/Track.h"

namespace mxr {

struct Transport {
    std::atomic<bool> playing{false};
    std::atomic<double> positionBeats{0.0};
    std::atomic<double> tempo{120.0};
    bool metronome = false;
};

class Project {
public:
    Project();

    ParameterStore& params() { return params_; }
    const ParameterStore& params() const { return params_; }

    Transport& transport() { return transport_; }
    const Transport& transport() const { return transport_; }

    std::vector<Track>& tracks() { return tracks_; }
    const std::vector<Track>& tracks() const { return tracks_; }

    Track* findTrack(TrackId id);
    const Track* findTrack(TrackId id) const;

    Clip* findClip(TrackId trackId, ClipId clipId);
    const Clip* findClip(TrackId trackId, ClipId clipId) const;

    Clip* findClipAnywhere(ClipId clipId, TrackId* outTrackId = nullptr);
    const Clip* findClipAnywhere(ClipId clipId, TrackId* outTrackId = nullptr) const;

    TrackId addTrack(std::string name);
    Track* insertTrack(TrackId id, std::string name);
    bool removeTrack(TrackId id);

    // Removes all tracks/parameters and resets transport. Used when loading.
    void clear();

    bool addClip(TrackId trackId, const Clip& clip);
    bool removeClip(TrackId trackId, ClipId clipId);
    bool moveClip(ClipId clipId, TrackId targetTrackId, double startBeats);

    bool setInstrument(TrackId trackId, const PluginSlot& slot);
    bool removeInstrument(TrackId trackId);
    PluginSlot* findInstrument(TrackId trackId);
    const PluginSlot* findInstrument(TrackId trackId) const;

    bool addPlugin(TrackId trackId, const PluginSlot& slot);
    bool insertPlugin(TrackId trackId, std::size_t index, const PluginSlot& slot);
    bool removePlugin(TrackId trackId, std::uint64_t slotId);
    bool movePlugin(TrackId trackId, std::uint64_t slotId, std::size_t newIndex);
    PluginSlot* findPlugin(TrackId trackId, std::uint64_t slotId);

    bool addMidiNote(TrackId trackId, ClipId clipId, const MidiNote& note);
    bool updateMidiNote(TrackId trackId, ClipId clipId, const MidiNote& note);
    bool removeMidiNote(TrackId trackId, ClipId clipId, std::uint64_t noteId);
    MidiNote* findMidiNote(TrackId trackId, ClipId clipId, std::uint64_t noteId);

    std::uint64_t allocId() { return nextId_++; }

    std::uint64_t revision() const { return revision_; }
    void markChanged() { ++revision_; }

private:
    ParameterStore params_;
    Transport transport_;
    std::vector<Track> tracks_;
    std::uint64_t nextId_ = 1;
    std::uint64_t revision_ = 1;
};

} // namespace mxr
