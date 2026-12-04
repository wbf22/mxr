#pragma once

#include <cstddef>
#include <limits>
#include <vector>

namespace mxr {

// A tempo change taking effect at `positionBeats` and lasting until the next
// change (or the end of the timeline). Beats are quarter notes.
struct TempoChange {
    double positionBeats = 0.0;
    double bpm = 120.0;
};

// Tempo in effect at `beats`.
inline double tempoAt(const std::vector<TempoChange>& map, double beats) {
    double bpm = map.empty() ? 120.0 : map.front().bpm;
    for (const TempoChange& change : map) {
        if (change.positionBeats <= beats + 1e-9) {
            bpm = change.bpm;
        } else {
            break;
        }
    }
    return bpm;
}

// Position (in beats) of the next tempo change strictly after `beats`, or
// infinity when there is none.
inline double nextTempoChangeAt(const std::vector<TempoChange>& map, double beats) {
    for (const TempoChange& change : map) {
        if (change.positionBeats > beats + 1e-9) return change.positionBeats;
    }
    return std::numeric_limits<double>::infinity();
}

// Seconds elapsed from beat 0 to `beats`, integrating the tempo map. Negative
// beats (used by the recording count-in pre-roll) extrapolate linearly with the
// tempo in effect at beat 0.
inline double timeAt(const std::vector<TempoChange>& map, double beats) {
    if (beats < 0.0) {
        const double startBpm = map.empty() ? 120.0 : map.front().bpm;
        return startBpm > 0.0 ? beats * 60.0 / startBpm : 0.0;
    }
    if (beats == 0.0) return 0.0;
    double seconds = 0.0;
    for (std::size_t i = 0; i < map.size(); ++i) {
        const double segmentStart = (i == 0) ? 0.0 : map[i].positionBeats;
        if (segmentStart >= beats) break;
        const double segmentEnd = (i + 1 < map.size()) ? map[i + 1].positionBeats : beats;
        const double end = (segmentEnd < beats) ? segmentEnd : beats;
        if (end > segmentStart && map[i].bpm > 0.0) {
            seconds += (end - segmentStart) * 60.0 / map[i].bpm;
        }
    }
    return seconds;
}

// Inverse of timeAt: the beat reached after `seconds` of real time.
inline double beatsAtTime(const std::vector<TempoChange>& map, double seconds) {
    if (seconds <= 0.0) return 0.0;
    if (map.empty()) return seconds * 120.0 / 60.0;
    double remaining = seconds;
    for (std::size_t i = 0; i < map.size(); ++i) {
        const double segmentStart = (i == 0) ? 0.0 : map[i].positionBeats;
        if (map[i].bpm <= 0.0) continue;
        const bool last = (i + 1 >= map.size());
        const double segmentEnd = last ? 0.0 : map[i + 1].positionBeats;
        const double segmentSeconds = last ? std::numeric_limits<double>::infinity()
                                           : (segmentEnd - segmentStart) * 60.0 / map[i].bpm;
        if (last || remaining <= segmentSeconds) {
            return segmentStart + remaining * map[i].bpm / 60.0;
        }
        remaining -= segmentSeconds;
    }
    return 0.0;
}

} // namespace mxr
