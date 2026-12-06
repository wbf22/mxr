#pragma once

#include <memory>
#include <string>

namespace mxr {

class Project;
class Engine;

enum class ExportBitDepth { F32, I16 };
enum class ExportChannels { Stereo, Mono };

struct ExportOptions {
    std::string path;
    ExportBitDepth bitDepth = ExportBitDepth::F32;
    ExportChannels channels = ExportChannels::Stereo;
};

// Incremental offline export. The whole-song render is bounded and stepped from
// the control thread so the UI can keep updating a progress bar instead of
// blocking on a single long call. The audio device is stopped in start() and
// restarted in finish(). Control thread only.
class ExportSession {
public:
    ExportSession(Project& project, Engine& engine, ExportOptions options);
    ~ExportSession();

    ExportSession(const ExportSession&) = delete;
    ExportSession& operator=(const ExportSession&) = delete;

    // Validates the project and opens the output file, then begins the render.
    // Returns false with an optional message on failure.
    bool start(std::string* error = nullptr);

    // Renders for up to `budgetMs` milliseconds of wall time. Returns true once
    // the whole song has been rendered.
    bool step(double budgetMs);

    // Closes the file and restarts the audio device. Idempotent; called
    // automatically by the destructor if it was not called first.
    void finish();

    float progress() const; // 0..1
    bool succeeded() const { return succeeded_; }
    const std::string& error() const { return error_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool succeeded_ = false;
    std::string error_;
};

// One-shot convenience wrapper: renders synchronously to completion.
bool exportProject(Project& project, Engine& engine, const ExportOptions& options,
                   std::string* error = nullptr);

} // namespace mxr
