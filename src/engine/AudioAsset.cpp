#include "engine/AudioAsset.h"

#include "miniaudio.h"

#include <cmath>
#include <cstdio>

namespace mxr {

std::shared_ptr<const AudioClipData> AssetLibrary::get(const std::string& key) const {
    auto it = assets_.find(key);
    return it == assets_.end() ? nullptr : it->second;
}

bool AssetLibrary::loadFile(const std::string& path, double targetSampleRate) {
    if (path.empty()) return false;
    if (assets_.count(path)) return true;
    if (targetSampleRate <= 0.0) targetSampleRate = 48000.0;

    ma_decoder_config config =
        ma_decoder_config_init(ma_format_f32, 2, static_cast<ma_uint32>(targetSampleRate));

    ma_decoder decoder;
    if (ma_decoder_init_file(path.c_str(), &config, &decoder) != MA_SUCCESS) {
        return false;
    }

    ma_uint64 length = 0;
    ma_decoder_get_length_in_pcm_frames(&decoder, &length);

    auto data = std::make_shared<AudioClipData>();
    data->sampleRate = targetSampleRate;
    data->channels = 2;
    if (length > 0) {
        data->samples.reserve(static_cast<std::size_t>(length) * 2);
    }

    constexpr ma_uint64 kChunkFrames = 4096;
    float buffer[kChunkFrames * 2];
    for (;;) {
        ma_uint64 read = 0;
        const ma_result result = ma_decoder_read_pcm_frames(&decoder, buffer, kChunkFrames, &read);
        if (read > 0) {
            data->samples.insert(data->samples.end(), buffer, buffer + read * 2);
        }
        if (result != MA_SUCCESS || read < kChunkFrames) break;
    }

    ma_decoder_uninit(&decoder);

    if (data->frameCount() == 0) return false;

    assets_[path] = data;
    return true;
}

std::string AssetLibrary::createTone(double seconds, double frequency, double sampleRate) {
    char key[64];
    std::snprintf(key, sizeof(key), "tone:%.2f:%.1f", seconds, frequency);
    const std::string name = key;

    if (assets_.count(name)) return name;

    auto data = std::make_shared<AudioClipData>();
    data->sampleRate = sampleRate;
    data->channels = 2;

    const std::size_t frames = static_cast<std::size_t>(seconds * sampleRate);
    data->samples.resize(frames * 2);

    constexpr double kTwoPi = 6.283185307179586;
    const std::size_t fade = static_cast<std::size_t>(0.01 * sampleRate);
    for (std::size_t i = 0; i < frames; ++i) {
        double envelope = 1.0;
        if (fade > 0 && i < fade) {
            envelope = static_cast<double>(i) / static_cast<double>(fade);
        } else if (fade > 0 && i + fade > frames) {
            envelope = static_cast<double>(frames - i) / static_cast<double>(fade);
        }
        const float sample =
            static_cast<float>(0.3 * envelope * std::sin(kTwoPi * frequency * i / sampleRate));
        data->samples[i * 2] = sample;
        data->samples[i * 2 + 1] = sample;
    }

    assets_[name] = data;
    return name;
}

void AssetLibrary::retainOnly(const std::unordered_set<std::string>& keep) {
    for (auto it = assets_.begin(); it != assets_.end();) {
        if (keep.count(it->first)) {
            ++it;
        } else {
            it = assets_.erase(it);
        }
    }
}

void AssetLibrary::add(const std::string& key, std::shared_ptr<const AudioClipData> data) {
    if (key.empty() || !data) return;
    assets_[key] = std::move(data);
}

double AssetLibrary::durationSeconds(const std::string& key) const {
    auto data = get(key);
    if (!data || data->sampleRate <= 0.0) return 0.0;
    return static_cast<double>(data->frameCount()) / data->sampleRate;
}

} // namespace mxr
