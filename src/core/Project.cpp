#include "core/Project.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace mxr {

namespace {

// Creates a track's automatable parameters. The master bus has no solo.
void createTrackParams(ParameterStore& params, Track& track, float volume, bool withSolo) {
    track.volumeParam =
        params.create(track.name + " Volume", ParamType::Float, {0.0f, 2.0f}, volume);
    track.panParam = params.create(track.name + " Pan", ParamType::Float, {-1.0f, 1.0f}, 0.0f);
    track.muteParam = params.create(track.name + " Mute", ParamType::Bool, {0.0f, 1.0f}, 0.0f);
    if (withSolo) {
        track.soloParam =
            params.create(track.name + " Solo", ParamType::Bool, {0.0f, 1.0f}, 0.0f);
    }
}

} // namespace

Project::Project() {
    initMaster();
    addTrack("Track 1");
}

void Project::initMaster() {
    master_ = Track{};
    master_.id = kMasterTrackId;
    master_.name = "Master";
    createTrackParams(params_, master_, 1.0f, /*withSolo=*/false);
}

Track* Project::findTrack(TrackId id) {
    if (id == kMasterTrackId) return &master_;
    auto it = std::find_if(tracks_.begin(), tracks_.end(), [id](const Track& t) { return t.id == id; });
    return it == tracks_.end() ? nullptr : &*it;
}

const Track* Project::findTrack(TrackId id) const {
    if (id == kMasterTrackId) return &master_;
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
    track.color = static_cast<int>(tracks_.size()) % kTrackColorCount;
    createTrackParams(params_, track, 1.0f, /*withSolo=*/true);
    tracks_.push_back(std::move(track));
    markChanged();
    return &tracks_.back();
}

Track* Project::insertTrackAt(Track track, std::size_t index, float volume) {
    std::vector<std::pair<ParamId, ParamId>> remap;
    const ParamId oldVolume = track.volumeParam;
    const ParamId oldPan = track.panParam;
    const float pan = params_.find(oldPan) ? params_.value(oldPan) : 0.0f;
    createTrackParams(params_, track, volume, /*withSolo=*/true);
    params_.setValue(track.panParam, pan);
    remap.emplace_back(oldVolume, track.volumeParam);
    remap.emplace_back(oldPan, track.panParam);

    auto rebind = [&](PluginSlot& slot) {
        if (const Param* enabled = params_.find(slot.enabledParam)) {
            const float value = enabled->value;
            slot.enabledParam = kInvalidParamId;
            ensurePluginEnabledParam(slot);
            params_.setValue(slot.enabledParam, value);
        }
        for (PluginParamBinding& binding : slot.paramBindings) {
            const Param* old = params_.find(binding.param);
            const ParamId fresh =
                params_.create(old ? old->name : std::string("Plugin parameter"), ParamType::Float,
                               {0.0f, 1.0f}, old ? old->value : 0.0f);
            remap.emplace_back(binding.param, fresh);
            binding.param = fresh;
        }
    };
    if (track.instrument) rebind(*track.instrument);
    for (PluginSlot& slot : track.inserts) rebind(slot);

    for (AutomationClip& lane : track.automation) {
        if (lane.target != AutomationTarget::Param) continue;
        for (const auto& entry : remap) {
            if (lane.param == entry.first) {
                lane.param = entry.second;
                break;
            }
        }
    }

    if (index > tracks_.size()) index = tracks_.size();
    auto it = tracks_.insert(tracks_.begin() + static_cast<std::ptrdiff_t>(index), std::move(track));
    markChanged();
    return &*it;
}

bool Project::setTrackName(TrackId id, std::string name) {
    Track* track = findTrack(id);
    if (!track || track->name == name) return false;
    track->name = std::move(name);
    markChanged();
    return true;
}

bool Project::setTrackColor(TrackId id, int color) {
    Track* track = findTrack(id);
    if (!track || track->color == color) return false;
    if (color < 0) color = 0;
    if (color >= kTrackColorCount) color = kTrackColorCount - 1;
    track->color = color;
    markChanged();
    return true;
}

bool Project::setTrackOutput(TrackId id, TrackId output) {
    Track* track = findTrack(id);
    if (!track || id == kMasterTrackId) return false;
    if (output != kMasterTrackId && !findTrack(output)) return false;
    if (output == track->output || !canRoute(id, output)) return false;
    track->output = output;
    markChanged();
    return true;
}

bool Project::canRoute(TrackId from, TrackId to) const {
    if (from == to) return false;
    if (to == kMasterTrackId) return from != kMasterTrackId;
    if (from == kMasterTrackId) return false;
    if (!findTrack(from) || !findTrack(to)) return false;

    // Walk the chain starting at `to`; reaching `from` means the edge closes a
    // cycle. A missing/unknown destination terminates safely at the master.
    TrackId current = to;
    while (current != kMasterTrackId) {
        if (current == from) return false;
        const Track* track = findTrack(current);
        if (!track) break;
        current = track->output;
    }
    return true;
}

TrackId Project::audioInputRoute(int channel) const {
    if (channel < 0 || channel >= static_cast<int>(audioInputRoutes_.size())) return 0;
    return audioInputRoutes_[static_cast<std::size_t>(channel)];
}

bool Project::setAudioInputRoute(int channel, TrackId track) {
    if (channel < 0) return false;
    if (track == kMasterTrackId || (track != 0 && !findTrack(track))) return false;
    const std::size_t index = static_cast<std::size_t>(channel);
    if (index >= audioInputRoutes_.size()) audioInputRoutes_.resize(index + 1, 0);
    if (audioInputRoutes_[index] == track) return false;
    audioInputRoutes_[index] = track;
    markChanged();
    return true;
}

void Project::resetAudioInputRoutes(std::vector<TrackId> routes) {
    for (TrackId& track : routes) {
        if (track == kMasterTrackId || (track != 0 && !findTrack(track))) track = 0;
    }
    audioInputRoutes_ = std::move(routes);
    markChanged();
}

void Project::clear() {
    tracks_.clear();
    params_.clear();
    initMaster();
    transport_.playing.store(false);
    transport_.positionBeats.store(0.0);
    timeSignatures_ = {{0.0, 4, 4}};
    tempoChanges_ = {{0.0, 120.0}};
    audioInputRoutes_.clear();
    markChanged();
}

bool Project::setTempo(double positionBeats, double bpm) {
    if (bpm < 1.0) bpm = 1.0;
    if (bpm > 999.0) bpm = 999.0;
    if (positionBeats < 0.0) positionBeats = 0.0;

    constexpr double kPosEps = 1e-6;
    constexpr double kBpmEps = 1e-6;
    bool changed = false;
    std::size_t index = tempoChanges_.size();

    for (std::size_t i = 0; i < tempoChanges_.size(); ++i) {
        if (std::fabs(tempoChanges_[i].positionBeats - positionBeats) < kPosEps) {
            index = i;
            break;
        }
    }

    if (index < tempoChanges_.size()) {
        if (std::fabs(tempoChanges_[index].bpm - bpm) > kBpmEps) {
            tempoChanges_[index].bpm = bpm;
            changed = true;
        }
    } else {
        TempoChange change{positionBeats, bpm};
        auto it = std::lower_bound(tempoChanges_.begin(), tempoChanges_.end(), change,
                                   [](const TempoChange& a, const TempoChange& b) {
                                       return a.positionBeats < b.positionBeats;
                                   });
        index = static_cast<std::size_t>(it - tempoChanges_.begin());
        tempoChanges_.insert(it, change);
        changed = true;
    }

    if (index > 0 &&
        std::fabs(tempoChanges_[index].bpm - tempoChanges_[index - 1].bpm) < kBpmEps) {
        tempoChanges_.erase(tempoChanges_.begin() + static_cast<std::ptrdiff_t>(index));
        changed = true;
    }

    if (changed) markChanged();
    return changed;
}

bool Project::removeTempo(double positionBeats) {
    constexpr double kEps = 1e-6;
    if (positionBeats < kEps) return false;
    auto it = std::find_if(tempoChanges_.begin(), tempoChanges_.end(),
                           [positionBeats](const TempoChange& change) {
                               return std::fabs(change.positionBeats - positionBeats) < kEps;
                           });
    if (it == tempoChanges_.end()) return false;
    tempoChanges_.erase(it);
    markChanged();
    return true;
}

void Project::resetTempoChanges(std::vector<TempoChange> tempoChanges) {
    for (TempoChange& change : tempoChanges) {
        if (change.bpm < 1.0) change.bpm = 1.0;
        if (change.bpm > 999.0) change.bpm = 999.0;
        if (change.positionBeats < 0.0) change.positionBeats = 0.0;
    }
    std::stable_sort(tempoChanges.begin(), tempoChanges.end(),
                     [](const TempoChange& a, const TempoChange& b) {
                         return a.positionBeats < b.positionBeats;
                     });

    constexpr double kEps = 1e-6;
    std::vector<TempoChange> normalized;
    for (const TempoChange& change : tempoChanges) {
        if (!normalized.empty() &&
            std::fabs(normalized.back().positionBeats - change.positionBeats) < kEps) {
            normalized.back() = change;
        } else {
            normalized.push_back(change);
        }
    }
    if (normalized.empty() || normalized.front().positionBeats > kEps) {
        normalized.insert(normalized.begin(), TempoChange{0.0, 120.0});
    }

    tempoChanges_ = std::move(normalized);
    markChanged();
}

bool Project::setTimeSignature(double positionBeats, int numerator, int denominator) {
    numerator = std::clamp(numerator, 1, 32);
    denominator = std::clamp(denominator, 1, 32);
    if (positionBeats < 0.0) positionBeats = 0.0;

    constexpr double kEps = 1e-6;
    bool changed = false;
    std::size_t index = timeSignatures_.size();

    for (std::size_t i = 0; i < timeSignatures_.size(); ++i) {
        if (std::fabs(timeSignatures_[i].positionBeats - positionBeats) < kEps) {
            index = i;
            break;
        }
    }

    if (index < timeSignatures_.size()) {
        if (timeSignatures_[index].numerator != numerator ||
            timeSignatures_[index].denominator != denominator) {
            timeSignatures_[index].numerator = numerator;
            timeSignatures_[index].denominator = denominator;
            changed = true;
        }
    } else {
        TimeSignature ts{positionBeats, numerator, denominator};
        auto it = std::lower_bound(timeSignatures_.begin(), timeSignatures_.end(), ts,
                                   [](const TimeSignature& a, const TimeSignature& b) {
                                       return a.positionBeats < b.positionBeats;
                                   });
        index = static_cast<std::size_t>(it - timeSignatures_.begin());
        timeSignatures_.insert(it, ts);
        changed = true;
    }

    // A change that matches the one before it is redundant, so drop it. This
    // lets editing a change back to the previous signature remove it entirely.
    if (index > 0 && timeSignatures_[index].numerator == timeSignatures_[index - 1].numerator &&
        timeSignatures_[index].denominator == timeSignatures_[index - 1].denominator) {
        timeSignatures_.erase(timeSignatures_.begin() + static_cast<std::ptrdiff_t>(index));
        changed = true;
    }

    if (changed) markChanged();
    return changed;
}

bool Project::removeTimeSignature(double positionBeats) {
    constexpr double kEps = 1e-6;
    if (positionBeats < kEps) return false; // the beat-0 signature is permanent
    auto it = std::find_if(timeSignatures_.begin(), timeSignatures_.end(),
                           [positionBeats](const TimeSignature& ts) {
                               return std::fabs(ts.positionBeats - positionBeats) < kEps;
                           });
    if (it == timeSignatures_.end()) return false;
    timeSignatures_.erase(it);
    markChanged();
    return true;
}

TimeSignature Project::timeSignatureAt(double beats) const {
    TimeSignature result;
    for (const TimeSignature& ts : timeSignatures_) {
        if (ts.positionBeats <= beats + 1e-9) {
            result = ts;
        } else {
            break;
        }
    }
    return result;
}

BarRange Project::barRangeAt(double beats, int barCount) const {
    const auto barLength = [](const TimeSignature& ts) {
        const double length =
            static_cast<double>(ts.numerator) * 4.0 / static_cast<double>(ts.denominator);
        return length > 0.0 ? length : 4.0;
    };

    const double position = std::max(0.0, beats);
    const TimeSignature current = timeSignatureAt(position);
    const double length = barLength(current);
    const double bars = std::floor((position - current.positionBeats + 1e-6) / length);

    BarRange range;
    range.startBeats = current.positionBeats + bars * length;
    range.endBeats = range.startBeats;
    for (int i = 0; i < barCount; ++i) {
        // Bars restart at each signature change, which cuts short a bar in progress.
        double next = range.endBeats + barLength(timeSignatureAt(range.endBeats));
        for (const TimeSignature& ts : timeSignatures_) {
            if (ts.positionBeats > range.endBeats + 1e-6) {
                next = std::min(next, ts.positionBeats);
                break;
            }
        }
        range.endBeats = next;
    }
    return range;
}

void Project::resetTimeSignatures(std::vector<TimeSignature> signatures) {
    for (TimeSignature& ts : signatures) {
        ts.numerator = std::clamp(ts.numerator, 1, 32);
        ts.denominator = std::clamp(ts.denominator, 1, 32);
        if (ts.positionBeats < 0.0) ts.positionBeats = 0.0;
    }
    std::stable_sort(signatures.begin(), signatures.end(),
                     [](const TimeSignature& a, const TimeSignature& b) {
                         return a.positionBeats < b.positionBeats;
                     });

    constexpr double kEps = 1e-6;
    std::vector<TimeSignature> normalized;
    for (const TimeSignature& ts : signatures) {
        if (!normalized.empty() && std::fabs(normalized.back().positionBeats - ts.positionBeats) < kEps) {
            normalized.back() = ts;
        } else {
            normalized.push_back(ts);
        }
    }
    if (normalized.empty() || normalized.front().positionBeats > kEps) {
        normalized.insert(normalized.begin(), TimeSignature{0.0, 4, 4});
    }

    timeSignatures_ = std::move(normalized);
    markChanged();
}

bool Project::removeTrack(TrackId id) {
    auto it = std::find_if(tracks_.begin(), tracks_.end(), [id](const Track& t) { return t.id == id; });
    if (it == tracks_.end()) return false;
    tracks_.erase(it);
    // Drop any input routes pointing at the deleted track.
    for (TrackId& route : audioInputRoutes_) {
        if (route == id) route = 0;
    }
    markChanged();
    return true;
}

bool Project::addClip(TrackId trackId, const Clip& clip) {
    if (trackId == kMasterTrackId) return false; // the master bus has no clips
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
    if (targetTrackId == kMasterTrackId) return false;
    if (!findTrack(targetTrackId)) return false;

    Clip moved = *found;
    moved.startBeats = startBeats;

    removeClip(sourceTrackId, clipId);
    addClip(targetTrackId, moved);
    return true;
}

bool Project::updateClip(TrackId trackId, const Clip& clip) {
    Clip* existing = findClip(trackId, clip.id);
    if (!existing) return false;
    *existing = clip;
    markChanged();
    return true;
}

AutomationClip* Project::findAutomationClip(TrackId trackId, AutomationClipId id) {
    Track* track = findTrack(trackId);
    if (!track) return nullptr;
    auto it = std::find_if(track->automation.begin(), track->automation.end(),
                           [id](const AutomationClip& a) { return a.id == id; });
    return it == track->automation.end() ? nullptr : &*it;
}

const AutomationClip* Project::findAutomationClip(TrackId trackId, AutomationClipId id) const {
    const Track* track = findTrack(trackId);
    if (!track) return nullptr;
    auto it = std::find_if(track->automation.begin(), track->automation.end(),
                           [id](const AutomationClip& a) { return a.id == id; });
    return it == track->automation.end() ? nullptr : &*it;
}

AutomationClip* Project::findAutomation(TrackId trackId, AutomationTarget target, ParamId param,
                                        int channel) {
    Track* track = findTrack(trackId);
    if (!track) return nullptr;
    auto it = std::find_if(track->automation.begin(), track->automation.end(),
                           [=](const AutomationClip& a) {
                               return a.target == target && a.param == param &&
                                      a.channel == channel;
                           });
    return it == track->automation.end() ? nullptr : &*it;
}

bool Project::addAutomationClip(TrackId trackId, const AutomationClip& clip) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    AutomationClip copy = clip;
    normalizeAutomationPoints(copy.points);
    track->automation.push_back(std::move(copy));
    markChanged();
    return true;
}

bool Project::removeAutomationClip(TrackId trackId, AutomationClipId id) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    auto it = std::find_if(track->automation.begin(), track->automation.end(),
                           [id](const AutomationClip& a) { return a.id == id; });
    if (it == track->automation.end()) return false;
    track->automation.erase(it);
    markChanged();
    return true;
}

std::vector<AutomationClip> Project::removePluginAutomation(TrackId trackId,
                                                           const PluginSlot& slot) {
    std::vector<AutomationClip> removed;
    Track* track = findTrack(trackId);
    if (!track || slot.paramBindings.empty()) return removed;
    auto bound = [&](const AutomationClip& lane) {
        if (lane.target != AutomationTarget::Param) return false;
        for (const PluginParamBinding& binding : slot.paramBindings) {
            if (binding.param == lane.param) return true;
        }
        return false;
    };
    auto keep = std::stable_partition(track->automation.begin(), track->automation.end(),
                                      [&](const AutomationClip& lane) { return !bound(lane); });
    removed.assign(std::make_move_iterator(keep), std::make_move_iterator(track->automation.end()));
    track->automation.erase(keep, track->automation.end());
    if (!removed.empty()) markChanged();
    return removed;
}

bool Project::updateAutomationClip(TrackId trackId, const AutomationClip& clip) {
    AutomationClip* existing = findAutomationClip(trackId, clip.id);
    if (!existing) return false;
    *existing = clip;
    normalizeAutomationPoints(existing->points);
    markChanged();
    return true;
}

void Project::ensurePluginEnabledParam(PluginSlot& slot) {
    if (params_.find(slot.enabledParam)) return;
    slot.enabledParam =
        params_.create(slot.name + " Enabled", ParamType::Bool, {0.0f, 1.0f}, 1.0f);
}

bool Project::pluginEnabled(const PluginSlot& slot) const {
    const Param* param = params_.find(slot.enabledParam);
    return !param || param->value > 0.5f;
}

bool Project::setInstrument(TrackId trackId, const PluginSlot& slot) {
    Track* track = findTrack(trackId);
    if (!track) return false;
    track->instrument = slot;
    ensurePluginEnabledParam(*track->instrument);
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
    auto it =
        track->inserts.insert(track->inserts.begin() + static_cast<std::ptrdiff_t>(index), slot);
    ensurePluginEnabledParam(*it);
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

ParamId Project::bindPluginParam(TrackId trackId, std::uint64_t slotId,
                                 std::uint32_t pluginParamId, const std::string& name,
                                 float value) {
    Track* track = findTrack(trackId);
    if (!track) return kInvalidParamId;
    PluginSlot* slot = nullptr;
    if (track->instrument && track->instrument->id == slotId) {
        slot = &*track->instrument;
    } else {
        for (PluginSlot& insert : track->inserts) {
            if (insert.id == slotId) slot = &insert;
        }
    }
    if (!slot) return kInvalidParamId;
    for (const PluginParamBinding& binding : slot->paramBindings) {
        if (binding.pluginParamId == pluginParamId) return binding.param;
    }
    const ParamId param = params_.create(name, ParamType::Float, {0.0f, 1.0f}, value);
    slot->paramBindings.push_back({pluginParamId, param});
    return param;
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
