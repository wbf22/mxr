#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "core/Param.h"

namespace mxr {

using AutomationClipId = std::uint64_t;

// What an automation clip drives. Param lanes write a ParameterStore value;
// PitchBend is a MIDI stream (normalized -1..1) sent to an instrument.
enum class AutomationTarget { Param, PitchBend };

struct AutomationPoint {
    double beat = 0.0;   // absolute timeline beats
    float value = 0.0f;  // param native units, or [-1, 1] for pitch bend
};

// A rectangular region of the timeline holding an automation curve, shown as a
// strip under a track's clips.
struct AutomationClip {
    AutomationClipId id = 0;
    AutomationTarget target = AutomationTarget::Param;
    ParamId param = kInvalidParamId;  // valid when target == Param
    int channel = 0;                  // used by MIDI targets
    std::string name;
    double startBeats = 0.0;
    double lengthBeats = 4.0;
    std::vector<AutomationPoint> points;  // sorted by beat
};

// Sorts by beat and keeps the last point written at a duplicate beat.
inline void normalizeAutomationPoints(std::vector<AutomationPoint>& points) {
    std::stable_sort(points.begin(), points.end(),
                     [](const AutomationPoint& a, const AutomationPoint& b) {
                         return a.beat < b.beat;
                     });
    if (points.empty()) return;
    std::size_t out = 1;
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (std::fabs(points[i].beat - points[out - 1].beat) < 1e-9) {
            points[out - 1] = points[i];
        } else {
            points[out++] = points[i];
        }
    }
    points.resize(out);
}

// Linear interpolation between points, clamped to the first/last value outside
// the point range. Returns `fallback` for an empty curve.
inline float evaluateAutomation(const std::vector<AutomationPoint>& points, double beat,
                                float fallback = 0.0f) {
    if (points.empty()) return fallback;
    if (beat <= points.front().beat) return points.front().value;
    if (beat >= points.back().beat) return points.back().value;

    std::size_t lo = 0;
    std::size_t hi = points.size() - 1;
    while (hi - lo > 1) {
        const std::size_t mid = (lo + hi) / 2;
        if (points[mid].beat <= beat) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    const AutomationPoint& a = points[lo];
    const AutomationPoint& b = points[hi];
    const double span = b.beat - a.beat;
    if (span <= 1e-12) return b.value;
    const double t = (beat - a.beat) / span;
    return static_cast<float>(a.value + (b.value - a.value) * t);
}

// Evaluates the last clip whose range covers `beat` (so a later clip overwrites
// an earlier one in the overlap), and `fallback` when no clip does.
inline float evaluateAutomation(const std::vector<AutomationClip>& clips, double beat,
                                float fallback = 0.0f) {
    const AutomationClip* active = nullptr;
    for (const AutomationClip& clip : clips) {
        if (beat >= clip.startBeats - 1e-9 && beat <= clip.startBeats + clip.lengthBeats + 1e-9) {
            active = &clip;
        }
    }
    if (!active) return fallback;
    return evaluateAutomation(active->points, beat, fallback);
}

} // namespace mxr
