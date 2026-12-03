#include "engine/ExportAudio.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "miniaudio.h"

#include "core/Project.h"
#include "engine/Engine.h"

namespace mxr {

namespace {

// Length of the song in beats: the furthest clip end across all tracks.
double projectEndBeats(const Project& project) {
    double maxEnd = 0.0;
    for (const Track& track : project.tracks()) {
        for (const Clip& clip : track.clips) {
            maxEnd = std::max(maxEnd, clip.startBeats + clip.lengthBeats);
        }
    }
    return maxEnd;
}

// A little silence after the last content so instrument/effect tails ring out.
constexpr double kTailSeconds = 2.0;

} // namespace

bool exportProject(Project& project, Engine& engine, const ExportOptions& options,
                   std::string* error) {
    auto fail = [&](const std::string& message) {
        if (error) *error = message;
        return false;
    };

    if (options.path.empty()) return fail("no output file specified");

    const double endBeats = projectEndBeats(project);
    if (endBeats <= 0.0) return fail("nothing to export");

    const std::vector<TempoChange>& tempoMap = project.tempoChanges();
    const double endSeconds = timeAt(tempoMap, endBeats);
    const double renderBeats = beatsAtTime(tempoMap, endSeconds + kTailSeconds);

    const int channels = options.channels == ExportChannels::Mono ? 1 : 2;
    const ma_format format =
        options.bitDepth == ExportBitDepth::I16 ? ma_format_s16 : ma_format_f32;

    ma_encoder_config config =
        ma_encoder_config_init(ma_encoding_format_wav, format,
                               static_cast<ma_uint32>(channels),
                               static_cast<ma_uint32>(engine.sampleRate()));
    ma_encoder encoder;
    if (ma_encoder_init_file(options.path.c_str(), &config, &encoder) != MA_SUCCESS) {
        return fail("could not open output file: " + options.path);
    }

    std::vector<float> converted;

    engine.stop();

    const bool rendered = engine.renderSong(
        renderBeats, [&](const float* interleaved, int frames) {
            const std::size_t sampleCount =
                static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels);
            converted.resize(sampleCount);
            if (channels == 1) {
                for (int i = 0; i < frames; ++i) {
                    converted[static_cast<std::size_t>(i)] =
                        0.5f * (interleaved[2 * i] + interleaved[2 * i + 1]);
                }
            } else {
                for (std::size_t i = 0; i < sampleCount; ++i) {
                    converted[i] = interleaved[i];
                }
            }

            if (format == ma_format_s16) {
                std::vector<std::int16_t> pcm(sampleCount);
                for (std::size_t i = 0; i < sampleCount; ++i) {
                    const float clamped = std::clamp(converted[i], -1.0f, 1.0f);
                    pcm[i] = static_cast<std::int16_t>(
                        std::lround(static_cast<double>(clamped) * 32767.0));
                }
                ma_uint64 written = 0;
                ma_encoder_write_pcm_frames(&encoder, pcm.data(),
                                            static_cast<ma_uint64>(frames), &written);
            } else {
                ma_uint64 written = 0;
                ma_encoder_write_pcm_frames(&encoder, converted.data(),
                                            static_cast<ma_uint64>(frames), &written);
            }
        });

    engine.start();

    ma_encoder_uninit(&encoder);

    if (!rendered) {
        std::remove(options.path.c_str());
        return fail("render failed");
    }
    return true;
}

} // namespace mxr
