#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class RemoveTrackCommand : public Command {
public:
    RemoveTrackCommand(TrackId id, std::string label = "Remove track")
        : id_(id), label_(std::move(label)) {}

    void apply(Project& project) override {
        dependents_.clear();
        routes_.clear();
        const std::vector<Track>& tracks = project.tracks();
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            if (tracks[i].id == id_) {
                index_ = i;
                captured_ = tracks[i];
                capturedVolume_ = project.params().value(tracks[i].volumeParam);
                break;
            }
        }
        if (!captured_) return;
        // Any track feeding into this one must not keep a dangling destination.
        for (const Track& track : project.tracks()) {
            if (track.id != id_ && track.output == id_) dependents_.push_back(track.id);
        }
        for (int channel = 0; channel < static_cast<int>(project.audioInputRoutes().size());
             ++channel) {
            if (project.audioInputRoute(channel) == id_) routes_.emplace_back(channel, id_);
        }
        project.removeTrack(id_);
        for (TrackId dependent : dependents_) project.setTrackOutput(dependent, kMasterTrackId);
    }

    void revert(Project& project) override {
        if (!captured_) return;
        project.insertTrackAt(*captured_, index_, capturedVolume_);
        for (TrackId dependent : dependents_) project.setTrackOutput(dependent, id_);
        for (const auto& route : routes_) project.setAudioInputRoute(route.first, route.second);
    }

    std::string name() const override { return label_; }

private:
    TrackId id_;
    std::string label_;
    std::size_t index_ = 0;
    std::optional<Track> captured_;
    float capturedVolume_ = 1.0f;
    std::vector<TrackId> dependents_;
    std::vector<std::pair<int, TrackId>> routes_;
};

} // namespace mxr
