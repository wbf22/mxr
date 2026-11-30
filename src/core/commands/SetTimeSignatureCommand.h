#pragma once

#include <cmath>
#include <string>
#include <utility>

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class SetTimeSignatureCommand : public Command {
public:
    SetTimeSignatureCommand(double positionBeats, int numerator, int denominator,
                            std::string label = "Set time signature")
        : positionBeats_(positionBeats), numerator_(numerator), denominator_(denominator),
          label_(std::move(label)) {}

    void apply(Project& project) override {
        if (!captured_) {
            for (const TimeSignature& ts : project.timeSignatures()) {
                if (std::fabs(ts.positionBeats - positionBeats_) < 1e-6) {
                    existed_ = true;
                    oldNumerator_ = ts.numerator;
                    oldDenominator_ = ts.denominator;
                    break;
                }
            }
            captured_ = true;
        }
        project.setTimeSignature(positionBeats_, numerator_, denominator_);
    }

    void revert(Project& project) override {
        if (existed_) {
            project.setTimeSignature(positionBeats_, oldNumerator_, oldDenominator_);
        } else {
            project.removeTimeSignature(positionBeats_);
        }
    }

    std::string name() const override { return label_; }

private:
    double positionBeats_;
    int numerator_;
    int denominator_;
    std::string label_;

    bool captured_ = false;
    bool existed_ = false;
    int oldNumerator_ = 4;
    int oldDenominator_ = 4;
};

} // namespace mxr
