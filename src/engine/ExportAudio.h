#pragma once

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

// Renders the song offline and writes a WAV file. The audio device is stopped
// for the duration of the render (plugin instances are shared with the audio
// thread) and restarted afterwards. Returns false with an optional error
// message on failure.
bool exportProject(Project& project, Engine& engine, const ExportOptions& options,
                   std::string* error = nullptr);

} // namespace mxr
