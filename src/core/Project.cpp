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
    Track track;
    track.id = allocId();
    track.name = std::move(name);
    tracks_.push_back(std::move(track));
    markChanged();
    return tracks_.back().id;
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

} // namespace mxr
