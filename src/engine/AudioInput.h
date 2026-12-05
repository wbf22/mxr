#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ma_device;

namespace mxr {

struct AudioDeviceInfo {
    std::string id;
    std::string name;

    bool operator==(const AudioDeviceInfo& other) const {
        return id == other.id && name == other.name;
    }
};

// Enumerates OS audio capture devices and captures interleaved f32 frames from
// one of them. The callback runs on the device's audio thread, so it must be
// real-time safe.
class AudioInput {
public:
    using Callback =
        std::function<void(const float* interleaved, int frames, int channels)>;

    AudioInput();
    ~AudioInput();

    AudioInput(const AudioInput&) = delete;
    AudioInput& operator=(const AudioInput&) = delete;

    // Refreshes and returns the capture devices the OS currently exposes. Safe
    // to call on the control thread.
    std::vector<AudioDeviceInfo> listDevices();

    // Native capture channel count of `deviceId` (from listDevices; empty
    // selects the default). Returns 0 when it cannot be determined.
    int channelCount(const std::string& deviceId);

    // Opens `deviceId` (from listDevices; empty selects the default device) at
    // `sampleRate` with `channels` interleaved channels and forwards frames to
    // `callback`. Returns false when no device could be opened.
    bool start(Callback callback, const std::string& deviceId, double sampleRate, int channels = 1);
    void stop();

    // The id of the currently open device, or empty when none.
    const std::string& currentDevice() const;

    // Actual capture sample rate of the open device.
    double sampleRate() const;

private:
    static void dataCallback(ma_device* device, void* output, const void* input,
                             std::uint32_t frameCount);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mxr
