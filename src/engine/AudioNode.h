#pragma once

namespace mxr {

struct ProcessContext {
    double sampleRate = 48000.0;
    int blockSize = 0;
    double positionBeats = 0.0;
    double beatsPerBlock = 0.0;
    double tempo = 120.0;
    double samplePosition = 0.0;
    bool playing = false;
};

class AudioNode {
public:
    virtual ~AudioNode() = default;

    virtual void prepare(double sampleRate, int blockSize) = 0;
    virtual void process(const ProcessContext& ctx, float* const* channels, int numChannels,
                         int numFrames) = 0;
};

} // namespace mxr
