#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace mxr {

// Read-ahead plugin delay compensation. A track's path latency is its own
// chain latency plus everything downstream of it (the buses it feeds, then the
// master inserts). Rendering a track's timeline that far ahead of the transport
// makes its output land exactly on the transport, so nothing needs delaying
// and live input only ever pays for the plugins it actually passes through.
struct LatencyPaths {
    std::vector<int> readAhead;   // per track: chain + downstream
    std::vector<int> downstream;  // per track: latency after its fader
    int maxReadAhead = 0;
};

// `chain[i]` is track i's own instrument + insert latency, `dest[i]` the index
// of the track it routes into (-1 = master), `order` an upstream-first
// processing order covering every track.
inline LatencyPaths computeLatencyPaths(const std::vector<int>& chain,
                                        const std::vector<int>& dest,
                                        const std::vector<std::size_t>& order,
                                        int masterLatency) {
    LatencyPaths paths;
    const std::size_t n = chain.size();
    paths.readAhead.assign(n, 0);
    paths.downstream.assign(n, 0);
    // Downstream tracks come later in `order`, so walking it backwards always
    // resolves a destination before the tracks feeding it.
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const std::size_t i = *it;
        if (i >= n) continue;
        const int d = i < dest.size() ? dest[i] : -1;
        if (d < 0 || static_cast<std::size_t>(d) >= n) {
            paths.downstream[i] = masterLatency;
        } else {
            paths.downstream[i] = chain[static_cast<std::size_t>(d)] +
                                  paths.downstream[static_cast<std::size_t>(d)];
        }
        paths.readAhead[i] = chain[i] + paths.downstream[i];
        paths.maxReadAhead = std::max(paths.maxReadAhead, paths.readAhead[i]);
    }
    return paths;
}

} // namespace mxr
