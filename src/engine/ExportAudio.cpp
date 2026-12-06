#include "engine/ExportAudio.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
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

struct ExportSession::Impl {
    Project* project = nullptr;
    Engine* engine = nullptr;
    ExportOptions options;

    ma_encoder encoder{};
    bool encoderOpen = false;

    int channels = 2;
    ma_format format = ma_format_f32;
    std::vector<float> converted;
    std::vector<std::int16_t> pcm;

    bool started = false;
    bool finished = false;
};

ExportSession::ExportSession(Project& project, Engine& engine, ExportOptions options)
    : impl_(std::make_unique<Impl>()) {
    impl_->project = &project;
    impl_->engine = &engine;
    impl_->options = std::move(options);
}

ExportSession::~ExportSession() {
    if (impl_) finish();
}

bool ExportSession::start(std::string* error) {
    auto fail = [&](const std::string& message) {
        error_ = message;
        if (error) *error = message;
        return false;
    };

    if (impl_->options.path.empty()) return fail("no output file specified");

    const double endBeats = projectEndBeats(*impl_->project);
    if (endBeats <= 0.0) return fail("nothing to export");

    const std::vector<TempoChange>& tempoMap = impl_->project->tempoChanges();
    const double endSeconds = timeAt(tempoMap, endBeats);
    const double renderBeats = beatsAtTime(tempoMap, endSeconds + kTailSeconds);

    impl_->channels = impl_->options.channels == ExportChannels::Mono ? 1 : 2;
    impl_->format =
        impl_->options.bitDepth == ExportBitDepth::I16 ? ma_format_s16 : ma_format_f32;

    ma_encoder_config config = ma_encoder_config_init(
        ma_encoding_format_wav, impl_->format, static_cast<ma_uint32>(impl_->channels),
        static_cast<ma_uint32>(impl_->engine->sampleRate()));
    if (ma_encoder_init_file(impl_->options.path.c_str(), &config, &impl_->encoder) != MA_SUCCESS) {
        return fail("could not open output file: " + impl_->options.path);
    }
    impl_->encoderOpen = true;

    impl_->engine->stop();

    const bool began = impl_->engine->beginRenderSong(
        renderBeats, [this](const float* interleaved, int frames) {
            Impl& s = *impl_;
            const std::size_t sampleCount =
                static_cast<std::size_t>(frames) * static_cast<std::size_t>(s.channels);
            s.converted.resize(sampleCount);
            if (s.channels == 1) {
                for (int i = 0; i < frames; ++i) {
                    s.converted[static_cast<std::size_t>(i)] =
                        0.5f * (interleaved[2 * i] + interleaved[2 * i + 1]);
                }
            } else {
                for (std::size_t i = 0; i < sampleCount; ++i) s.converted[i] = interleaved[i];
            }

            if (s.format == ma_format_s16) {
                s.pcm.resize(sampleCount);
                for (std::size_t i = 0; i < sampleCount; ++i) {
                    const float clamped = std::clamp(s.converted[i], -1.0f, 1.0f);
                    s.pcm[i] = static_cast<std::int16_t>(
                        std::lround(static_cast<double>(clamped) * 32767.0));
                }
                ma_uint64 written = 0;
                ma_encoder_write_pcm_frames(&s.encoder, s.pcm.data(),
                                            static_cast<ma_uint64>(frames), &written);
            } else {
                ma_uint64 written = 0;
                ma_encoder_write_pcm_frames(&s.encoder, s.converted.data(),
                                            static_cast<ma_uint64>(frames), &written);
            }
        });

    if (!began) {
        ma_encoder_uninit(&impl_->encoder);
        impl_->encoderOpen = false;
        impl_->engine->start();
        return fail("render failed");
    }

    impl_->started = true;
    return true;
}

bool ExportSession::step(double budgetMs) {
    if (!impl_ || !impl_->started || impl_->finished) return true;

    // Render one engine block at a time until the wall-clock budget is spent,
    // so the UI gets a frame back even on a long song.
    constexpr long long kChunkFrames = 4096;
    const auto begin = std::chrono::steady_clock::now();

    bool done = false;
    for (;;) {
        done = impl_->engine->renderSongChunk(kChunkFrames);
        if (done) break;
        const std::chrono::duration<double, std::milli> elapsed =
            std::chrono::steady_clock::now() - begin;
        if (elapsed.count() >= budgetMs) break;
    }

    if (done) succeeded_ = true;
    return done;
}

void ExportSession::finish() {
    if (!impl_ || !impl_->started || impl_->finished) return;
    impl_->finished = true;

    impl_->engine->endRenderSong();
    if (impl_->encoderOpen) {
        ma_encoder_uninit(&impl_->encoder);
        impl_->encoderOpen = false;
    }
    impl_->engine->start();

    if (!succeeded_) {
        std::remove(impl_->options.path.c_str());
        if (error_.empty()) error_ = "render failed";
    }
}

float ExportSession::progress() const {
    if (!impl_) return 0.0f;
    if (impl_->finished) return succeeded_ ? 1.0f : 0.0f;
    return impl_->engine->renderSongProgress();
}

bool exportProject(Project& project, Engine& engine, const ExportOptions& options,
                   std::string* error) {
    ExportSession session(project, engine, options);
    if (!session.start(error)) return false;
    while (!session.step(1.0e9)) {
    }
    session.finish();
    if (!session.succeeded()) {
        if (error) *error = session.error();
        return false;
    }
    return true;
}

} // namespace mxr
