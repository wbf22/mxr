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
//
// Saving removes track folders and clip files left over from an earlier save
// into the same folder, so deleted tracks and clips don't come back on load.
// `reuseExistingAudio` skips rewriting audio_clip_<id>.wav files that already
// exist; only safe for a folder this session owns (autosave recovery), where a
// clip id always maps to the same audio.
bool saveProject(const Project& project, const Engine& engine, const std::string& directory,
                 std::string* error = nullptr, bool reuseExistingAudio = false);

bool loadProject(Project& project, Engine& engine, const std::string& directory,
                 std::string* error = nullptr);

} // namespace mxr
