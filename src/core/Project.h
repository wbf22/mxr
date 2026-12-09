#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/ParameterStore.h"
#include "core/TempoMap.h"
#include "core/Track.h"

namespace mxr {

struct Transport {
    std::atomic<bool> playing{false};
    std::atomic<double> positionBeats{0.0};
    std::atomic<double> tempo{120.0};
    std::atomic<bool> metronome{false};
    // Loop region, read by the audio thread each block. `loopEnd <= loopStart`
    // (or disabled) means no looping.
    std::atomic<bool> loopEnabled{false};
    std::atomic<double> loopStartBeats{0.0};
    std::atomic<double> loopEndBeats{0.0};
};

// A time signature change taking effect at `positionBeats` and remaining in
// effect until the next change (or the end of the timeline). Distances are in
// quarter-note beats, so a bar spans `numerator * 4 / denominator` beats.
struct TimeSignature {
    double positionBeats = 0.0;
    int numerator = 4;
    int denominator = 4;
};

struct BarRange {
    double startBeats = 0.0;
    double endBeats = 0.0;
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

    // The master bus. Always present, never part of tracks(). Its inserts receive
    // the summed output of every track.
    Track& master() { return master_; }
    const Track& master() const { return master_; }

    // Sorted time signature map; always contains at least one entry at position 0.
    const std::vector<TimeSignature>& timeSignatures() const { return timeSignatures_; }

    // Inserts a change at (approximately) `positionBeats`, replacing an existing
    // one at the same spot. Returns false if nothing changed.
    bool setTimeSignature(double positionBeats, int numerator, int denominator);
    // Removes the change at `positionBeats`; the initial signature (beat 0) and
    // missing entries are left untouched. Returns false if nothing was removed.
    bool removeTimeSignature(double positionBeats);
    // The signature in effect at `beats` (defaults to 4/4 before the first change).
    TimeSignature timeSignatureAt(double beats) const;
    // `barCount` bars starting at the bar containing `beats`.
    BarRange barRangeAt(double beats, int barCount) const;
    // Replaces the whole map, normalizing order and guaranteeing a beat-0 entry.
    void resetTimeSignatures(std::vector<TimeSignature> signatures);

    // Sorted tempo map; always contains at least one entry at position 0.
    const std::vector<TempoChange>& tempoChanges() const { return tempoChanges_; }

    // Inserts a change at (approximately) `positionBeats`, replacing an existing
    // one at the same spot and dropping a change that matches the previous one.
    bool setTempo(double positionBeats, double bpm);
    bool removeTempo(double positionBeats);
    double tempoAt(double beats) const { return mxr::tempoAt(tempoChanges_, beats); }
    // Replaces the whole map, normalizing order and guaranteeing a beat-0 entry.
    void resetTempoChanges(std::vector<TempoChange> tempoChanges);

    Track* findTrack(TrackId id);
    const Track* findTrack(TrackId id) const;

    Clip* findClip(TrackId trackId, ClipId clipId);
    const Clip* findClip(TrackId trackId, ClipId clipId) const;

    Clip* findClipAnywhere(ClipId clipId, TrackId* outTrackId = nullptr);
    const Clip* findClipAnywhere(ClipId clipId, TrackId* outTrackId = nullptr) const;

    TrackId addTrack(std::string name);
    Track* insertTrack(TrackId id, std::string name);
    // Inserts a fully-formed track at `index` (clamped), assigning its volume
    // parameter initialized to `volume`. Used to duplicate tracks; the caller
    // supplies fresh ids for the track, its clips, automation, and plugin
    // slots. The copy gets its own volume and plugin-parameter Params, and its
    // automation lanes are pointed at them.
    Track* insertTrackAt(Track track, std::size_t index, float volume);
    bool removeTrack(TrackId id);

    // Renames a track (including the master bus). Returns false if the track is
    // missing or already has that name.
    bool setTrackName(TrackId id, std::string name);

    // Sets a track's palette color index. Returns false if the track is missing
    // or already has that color.
    bool setTrackColor(TrackId id, int color);

    // Routes a track's post-fader output into another track or the master bus.
    // Returns false if the track is missing, the destination does not exist, or
    // the change would create a feedback cycle.
    bool setTrackOutput(TrackId id, TrackId output);
    // Whether routing `from`'s output into `to` is legal: `to` must be the
    // master bus or an existing track, must differ from `from`, and must not
    // already feed (directly or transitively) into `from`.
    bool canRoute(TrackId from, TrackId to) const;

    // Audio input routing: maps a physical capture channel (0-based) to the
    // track that records it when armed for audio. A value of 0 means unmapped.
    const std::vector<TrackId>& audioInputRoutes() const { return audioInputRoutes_; }
    // The track mapped to `channel`, or 0 when none.
    TrackId audioInputRoute(int channel) const;
    // Maps `channel` to `track` (0 clears it). Returns false if `track` is not a
    // real track or the entry already has that value.
    bool setAudioInputRoute(int channel, TrackId track);
    void resetAudioInputRoutes(std::vector<TrackId> routes);

    // Removes all tracks/parameters and resets transport. Used when loading.
    void clear();

    bool addClip(TrackId trackId, const Clip& clip);
    bool removeClip(TrackId trackId, ClipId clipId);
    bool moveClip(ClipId clipId, TrackId targetTrackId, double startBeats);
    // Replaces a clip in place (matched by id), e.g. to trim its bounds.
    bool updateClip(TrackId trackId, const Clip& clip);

    AutomationClip* findAutomationClip(TrackId trackId, AutomationClipId id);
    const AutomationClip* findAutomationClip(TrackId trackId, AutomationClipId id) const;
    // The lane already targeting this param/pitch, if any (used to de-duplicate).
    AutomationClip* findAutomation(TrackId trackId, AutomationTarget target, ParamId param,
                                   int channel = 0);
    bool addAutomationClip(TrackId trackId, const AutomationClip& clip);
    bool removeAutomationClip(TrackId trackId, AutomationClipId id);
    bool updateAutomationClip(TrackId trackId, const AutomationClip& clip);
    // Removes (and returns) the automation lanes driving parameters of `slot`,
    // used when the plugin itself is removed or replaced.
    std::vector<AutomationClip> removePluginAutomation(TrackId trackId, const PluginSlot& slot);

    // Gives the slot its enabled Param if it has none yet. Commands call this
    // before adding a slot so redo keeps the same ParamId.
    void ensurePluginEnabledParam(PluginSlot& slot);
    // A slot without an enabled Param counts as enabled.
    bool pluginEnabled(const PluginSlot& slot) const;

    bool setInstrument(TrackId trackId, const PluginSlot& slot);
    bool removeInstrument(TrackId trackId);
    PluginSlot* findInstrument(TrackId trackId);
    const PluginSlot* findInstrument(TrackId trackId) const;

    bool addPlugin(TrackId trackId, const PluginSlot& slot);
    bool insertPlugin(TrackId trackId, std::size_t index, const PluginSlot& slot);
    bool removePlugin(TrackId trackId, std::uint64_t slotId);
    bool movePlugin(TrackId trackId, std::uint64_t slotId, std::size_t newIndex);
    PluginSlot* findPlugin(TrackId trackId, std::uint64_t slotId);

    // The Param mirroring `pluginParamId` on the instrument or insert `slotId`,
    // created (range 0..1, initialized to `value`) on first use. Idempotent, so
    // redoing a command that binds gets the same ParamId back. Returns
    // kInvalidParamId if the slot does not exist.
    ParamId bindPluginParam(TrackId trackId, std::uint64_t slotId, std::uint32_t pluginParamId,
                            const std::string& name, float value);

    bool addMidiNote(TrackId trackId, ClipId clipId, const MidiNote& note);
    bool updateMidiNote(TrackId trackId, ClipId clipId, const MidiNote& note);
    bool removeMidiNote(TrackId trackId, ClipId clipId, std::uint64_t noteId);
    MidiNote* findMidiNote(TrackId trackId, ClipId clipId, std::uint64_t noteId);

    std::uint64_t allocId() { return nextId_++; }

    std::uint64_t revision() const { return revision_; }
    void markChanged() { ++revision_; }

private:
    void initMaster();

    ParameterStore params_;
    Transport transport_;
    std::vector<Track> tracks_;
    Track master_;
    std::vector<TimeSignature> timeSignatures_ = {{0.0, 4, 4}};
    std::vector<TempoChange> tempoChanges_ = {{0.0, 120.0}};
    std::vector<TrackId> audioInputRoutes_;
    std::uint64_t nextId_ = 1;
    std::uint64_t revision_ = 1;
};

} // namespace mxr
