#include "engine/AudioInput.h"

#include "miniaudio.h"

#include <cstdio>
#include <cstdlib>

namespace mxr {

struct AudioInput::Impl {
    ma_context context{};
    bool contextReady = false;
    std::vector<ma_device_info> captureDevices;
    ma_device device{};
    bool open = false;
    std::string currentId;
    Callback callback;
};

AudioInput::AudioInput() : impl_(std::make_unique<Impl>()) {}

AudioInput::~AudioInput() {
    stop();
    if (impl_->contextReady) {
        ma_context_uninit(&impl_->context);
        impl_->contextReady = false;
    }
}

std::vector<AudioDeviceInfo> AudioInput::listDevices() {
    std::vector<AudioDeviceInfo> result;
    impl_->captureDevices.clear();

    // Keep one context alive for the whole lifetime so that device ids we hand
    // out remain valid when we later open a device with them.
    if (!impl_->contextReady) {
        if (ma_context_init(nullptr, 0, nullptr, &impl_->context) != MA_SUCCESS) return result;
        impl_->contextReady = true;
    }

    ma_device_info* playbackInfos = nullptr;
    ma_uint32 playbackCount = 0;
    ma_device_info* captureInfos = nullptr;
    ma_uint32 captureCount = 0;
    if (ma_context_get_devices(&impl_->context, &playbackInfos, &playbackCount, &captureInfos,
                               &captureCount) == MA_SUCCESS) {
        impl_->captureDevices.assign(captureInfos, captureInfos + captureCount);
        for (ma_uint32 i = 0; i < captureCount; ++i) {
            AudioDeviceInfo info;
            info.id = std::to_string(i);
            info.name = captureInfos[i].name;
            result.push_back(std::move(info));
        }
    }

    return result;
}

int AudioInput::channelCount(const std::string& deviceId) {
    if (!impl_->contextReady) {
        if (ma_context_init(nullptr, 0, nullptr, &impl_->context) != MA_SUCCESS) return 0;
        impl_->contextReady = true;
    }
    if (impl_->captureDevices.empty()) listDevices();
    if (impl_->captureDevices.empty()) return 0;

    std::size_t index = 0;
    if (!deviceId.empty()) {
        try {
            index = static_cast<std::size_t>(std::stoull(deviceId));
        } catch (...) {
            return 0;
        }
    }
    if (index >= impl_->captureDevices.size()) return 0;

    ma_device_info info{};
    if (ma_context_get_device_info(&impl_->context, ma_device_type_capture,
                                   &impl_->captureDevices[index].id, &info) != MA_SUCCESS) {
        return 0;
    }
    int channels = 0;
    for (ma_uint32 i = 0; i < info.nativeDataFormatCount; ++i) {
        const int count = static_cast<int>(info.nativeDataFormats[i].channels);
        if (count > channels) channels = count;
    }
    return channels;
}

bool AudioInput::start(Callback callback, const std::string& deviceId, double sampleRate,
                       int channels) {
    stop();
    impl_->callback = std::move(callback);

    if (!impl_->contextReady) {
        if (ma_context_init(nullptr, 0, nullptr, &impl_->context) != MA_SUCCESS) return false;
        impl_->contextReady = true;
    }
    if (impl_->captureDevices.empty()) listDevices();

    const ma_device_id* deviceID = nullptr;
    if (!deviceId.empty()) {
        try {
            const std::size_t index = static_cast<std::size_t>(std::stoull(deviceId));
            if (index < impl_->captureDevices.size()) {
                deviceID = &impl_->captureDevices[index].id;
            }
        } catch (...) {
        }
    }

    ma_device_config config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_f32;
    config.capture.channels = channels > 0 ? static_cast<ma_uint32>(channels) : 1;
    config.capture.pDeviceID = deviceID;
    config.sampleRate = static_cast<ma_uint32>(sampleRate > 0.0 ? sampleRate : 48000.0);
    config.dataCallback = &AudioInput::dataCallback;
    config.pUserData = this;

    if (ma_device_init(&impl_->context, &config, &impl_->device) != MA_SUCCESS) {
        std::fprintf(stderr, "mxr: could not open audio input device '%s'\n", deviceId.c_str());
        return false;
    }
    if (ma_device_start(&impl_->device) != MA_SUCCESS) {
        ma_device_uninit(&impl_->device);
        std::fprintf(stderr, "mxr: could not start audio input device '%s'\n", deviceId.c_str());
        return false;
    }

    impl_->open = true;
    impl_->currentId = deviceId;
    return true;
}

void AudioInput::stop() {
    if (impl_->open) {
        ma_device_stop(&impl_->device);
        ma_device_uninit(&impl_->device);
        impl_->open = false;
        impl_->currentId.clear();
    }
    impl_->callback = nullptr;
}

const std::string& AudioInput::currentDevice() const {
    return impl_->currentId;
}

double AudioInput::sampleRate() const {
    if (!impl_->open) return 0.0;
    return static_cast<double>(impl_->device.sampleRate);
}

void AudioInput::dataCallback(ma_device* device, void* /*output*/, const void* input,
                              std::uint32_t frameCount) {
    auto* self = static_cast<AudioInput*>(device->pUserData);
    if (!self || !input || !self->impl_->callback) return;
    const auto* samples = static_cast<const float*>(input);
    self->impl_->callback(samples, static_cast<int>(frameCount),
                          static_cast<int>(device->capture.channels));
}

} // namespace mxr
