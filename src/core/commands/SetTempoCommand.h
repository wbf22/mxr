#pragma once

#include <cmath>
#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class SetTempoCommand : public Command {
public:
    SetTempoCommand(double positionBeats, double bpm, std::string label = "Set tempo")
        : positionBeats_(positionBeats), bpm_(bpm), label_(std::move(label)) {}

    void apply(Project& project) override {
        if (!captured_) {
            for (const TempoChange& change : project.tempoChanges()) {
                if (std::fabs(change.positionBeats - positionBeats_) < 1e-6) {
                    existed_ = true;
                    oldBpm_ = change.bpm;
                    break;
                }
            }
            captured_ = true;
        }
        project.setTempo(positionBeats_, bpm_);
    }

    void revert(Project& project) override {
        if (existed_) {
            project.setTempo(positionBeats_, oldBpm_);
        } else {
            project.removeTempo(positionBeats_);
        }
    }

    std::string name() const override { return label_; }

private:
    double positionBeats_;
    double bpm_;
    std::string label_;

    bool captured_ = false;
    bool existed_ = false;
    double oldBpm_ = 120.0;
};

} // namespace mxr
