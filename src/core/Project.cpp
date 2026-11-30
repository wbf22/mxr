#include "core/Project.h"

#include <algorithm>
#include <utility>

namespace mxr {

Project::Project() {
    addTrack("Track 1");
}

Track* Project::findTrack(TrackId id) {
    auto it = std::find_if(tracks_.begin(), tracks_.end(), [id](const Track& t) { return t.id == id; });
    return it == tracks_.end() ? nullptr : &*it;
}

const Track* Project::findTrack(TrackId id) const {
    auto it = std::find_if(tracks_.begin(), tracks_.end(), [id](const Track& t) { return t.id == id; });
    return it == tracks_.end() ? nullptr : &*it;
}

Clip* Project::findClip(TrackId trackId, ClipId clipId) {
    Track* track = findTrack(trackId);
    if (!track) return nullptr;
    auto it = std::find_if(track->clips.begin(), track->clips.end(),
                           [clipId](const Clip& c) { return c.id == clipId; });
    return it == track->clips.end() ? nullptr : &*it;
}

const Clip* Project::findClip(TrackId trackId, ClipId clipId) const {
    const Track* track = findTrack(trackId);
    if (!track) return nullptr;
    auto it = std::find_if(track->clips.begin(), track->clips.end(),
                           [clipId](const Clip& c) { return c.id == clipId; });
    return it == track->clips.end() ? nullptr : &*it;
}

TrackId Project::addTrack(std::string name) {
    return insertTrack(allocId(), std::move(name))->id;
}

Track* Project::insertTrack(TrackId id, std::string name) {
    Track track;
    track.id = id;
    track.name = std::move(name);
    track.volumeParam = params_.create(track.name + " Volume", ParamType::Float, {0.0f, 2.0f}, 1.0f);
    tracks_.push_back(std::move(track));
    markChanged();
    return &tracks_.back();
}

void Project::clear() {
    tracks_.clear();
    params_.clear();
    transport_.playing.store(false);
    transport_.positionBeats.store(0.0);
    markChanged();
}

bool Project::removeTrack(TrackId id) {
    auto it = std::find_if(tracks_.begin(), tracks_.end(), [id](const Track& t) { return t.id == id; });
    if (it == tracks_.end()) return false;
    tracks_.erase(it);
    markChanged();
    return true;
}

bool Project::addClip(TrackId trackId, const Clip& clip) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    track->clips.push_back(clip);
    markChanged();
    return true;
}

bool Project::removeClip(TrackId trackId, ClipId clipId) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    auto it = std::find_if(track->clips.begin(), track->clips.end(),
                           [clipId](const Clip& c) { return c.id == clipId; });
    if (it == track->clips.end()) return false;
    track->clips.erase(it);
    markChanged();
    return true;
}

Clip* Project::findClipAnywhere(ClipId clipId, TrackId* outTrackId) {
    for (Track& track : tracks_) {
        for (Clip& clip : track.clips) {
            if (clip.id == clipId) {
                if (outTrackId) *outTrackId = track.id;
                return &clip;
            }
        }
    }
    return nullptr;
}

const Clip* Project::findClipAnywhere(ClipId clipId, TrackId* outTrackId) const {
    for (const Track& track : tracks_) {
        for (const Clip& clip : track.clips) {
            if (clip.id == clipId) {
                if (outTrackId) *outTrackId = track.id;
                return &clip;
            }
        }
    }
    return nullptr;
}

bool Project::moveClip(ClipId clipId, TrackId targetTrackId, double startBeats) {
    TrackId sourceTrackId = 0;
    const Clip* found = findClipAnywhere(clipId, &sourceTrackId);
    if (!found) return false;
    if (!findTrack(targetTrackId)) return false;

    Clip moved = *found;
    moved.startBeats = startBeats;

    removeClip(sourceTrackId, clipId);
    addClip(targetTrackId, moved);
    return true;
}

bool Project::setInstrument(TrackId trackId, const PluginSlot& slot) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    track->instrument = slot;
    markChanged();
    return true;
}

bool Project::removeInstrument(TrackId trackId) {
    Track* track = findTrack(trackId);
    if (!track || !track->instrument) return false;
    track->instrument.reset();
    markChanged();
    return true;
}

PluginSlot* Project::findInstrument(TrackId trackId) {
    Track* track = findTrack(trackId);
    return (track && track->instrument) ? &*track->instrument : nullptr;
}

const PluginSlot* Project::findInstrument(TrackId trackId) const {
    const Track* track = findTrack(trackId);
    return (track && track->instrument) ? &*track->instrument : nullptr;
}

bool Project::addPlugin(TrackId trackId, const PluginSlot& slot) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    return insertPlugin(trackId, track->inserts.size(), slot);
}

bool Project::insertPlugin(TrackId trackId, std::size_t index, const PluginSlot& slot) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    if (index > track->inserts.size()) index = track->inserts.size();
    track->inserts.insert(track->inserts.begin() + static_cast<std::ptrdiff_t>(index), slot);
    markChanged();
    return true;
}

bool Project::removePlugin(TrackId trackId, std::uint64_t slotId) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    auto it = std::find_if(track->inserts.begin(), track->inserts.end(),
                           [slotId](const PluginSlot& s) { return s.id == slotId; });
    if (it == track->inserts.end()) return false;
    track->inserts.erase(it);
    markChanged();
    return true;
}

bool Project::movePlugin(TrackId trackId, std::uint64_t slotId, std::size_t newIndex) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    auto it = std::find_if(track->inserts.begin(), track->inserts.end(),
                           [slotId](const PluginSlot& s) { return s.id == slotId; });
    if (it == track->inserts.end()) return false;

    PluginSlot slot = *it;
    track->inserts.erase(it);
    if (newIndex > track->inserts.size()) newIndex = track->inserts.size();
    track->inserts.insert(track->inserts.begin() + static_cast<std::ptrdiff_t>(newIndex), slot);
    markChanged();
    return true;
}

PluginSlot* Project::findPlugin(TrackId trackId, std::uint64_t slotId) {
    Track* track = findTrack(trackId);
    if (!track) return nullptr;
    auto it = std::find_if(track->inserts.begin(), track->inserts.end(),
                           [slotId](const PluginSlot& s) { return s.id == slotId; });
    return it == track->inserts.end() ? nullptr : &*it;
}

bool Project::addMidiNote(TrackId trackId, ClipId clipId, const MidiNote& note) {
    Clip* clip = findClip(trackId, clipId);
    if (!clip) return false;
    clip->notes.push_back(note);
    markChanged();
    return true;
}

bool Project::updateMidiNote(TrackId trackId, ClipId clipId, const MidiNote& note) {
    Clip* clip = findClip(trackId, clipId);
    if (!clip) return false;
    auto it = std::find_if(clip->notes.begin(), clip->notes.end(),
                           [&note](const MidiNote& n) { return n.id == note.id; });
    if (it == clip->notes.end()) return false;
    *it = note;
    markChanged();
    return true;
}

bool Project::removeMidiNote(TrackId trackId, ClipId clipId, std::uint64_t noteId) {
    Clip* clip = findClip(trackId, clipId);
    if (!clip) return false;
    auto it = std::find_if(clip->notes.begin(), clip->notes.end(),
                           [noteId](const MidiNote& n) { return n.id == noteId; });
    if (it == clip->notes.end()) return false;
    clip->notes.erase(it);
    markChanged();
    return true;
}

MidiNote* Project::findMidiNote(TrackId trackId, ClipId clipId, std::uint64_t noteId) {
    Clip* clip = findClip(trackId, clipId);
    if (!clip) return nullptr;
    auto it = std::find_if(clip->notes.begin(), clip->notes.end(),
                           [noteId](const MidiNote& n) { return n.id == noteId; });
    return it == clip->notes.end() ? nullptr : &*it;
}

} // namespace mxr
