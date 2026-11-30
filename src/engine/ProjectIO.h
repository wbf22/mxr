#pragma once

#include <string>

namespace mxr {

class Project;
class Engine;

// Project folder layout:
//   project_settings.csv
//   track1/
//     track.csv
//     plugins.csv
//     clips.csv
//     midi_clip_<id>.csv
//     audio_clip_<id>.wav
//   track2/ ...
bool saveProject(const Project& project, const Engine& engine, const std::string& directory,
                 std::string* error = nullptr);

bool loadProject(Project& project, Engine& engine, const std::string& directory,
                 std::string* error = nullptr);

} // namespace mxr
