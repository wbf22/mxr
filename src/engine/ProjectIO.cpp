#include "engine/ProjectIO.h"

#include "miniaudio.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "core/Project.h"
#include "engine/AudioAsset.h"
#include "engine/Engine.h"

namespace mxr {
namespace {

namespace fs = std::filesystem;

std::string num(double value) {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    return buffer;
}

std::string csvEscape(const std::string& value) {
    if (value.find_first_of(",\"\n\r") == std::string::npos) return value;
    std::string out = "\"";
    for (char c : value) {
        if (c == '"') out += '"';
        out += c;
    }
    out += '"';
    return out;
}

std::string sanitizeFileName(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 32 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|') {
            out += '_';
        } else {
            out += c;
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    std::size_t start = 0;
    while (start < out.size() && out[start] == ' ') ++start;
    out.erase(0, start);
    return out.empty() ? "plugin" : out;
}

std::vector<std::string> parseCsvLine(const std::string& line) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    field += '"';
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                field += c;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            fields.push_back(field);
            field.clear();
        } else if (c != '\r') {
            field += c;
        }
    }
    fields.push_back(field);
    return fields;
}

// Reads all rows, skipping the header line.
std::vector<std::vector<std::string>> readCsv(const fs::path& path) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(path);
    if (!in) return rows;
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (first) {
            first = false;
            continue; // header
        }
        rows.push_back(parseCsvLine(line));
    }
    return rows;
}

void writeMidiClip(const fs::path& path, const Clip& clip) {
    std::ofstream out(path);
    out << "note_id,pitch,start_beats,length_beats,velocity\n";
    for (const MidiNote& note : clip.notes) {
        out << note.id << "," << note.pitch << "," << num(note.startBeats) << ","
            << num(note.lengthBeats) << "," << num(note.velocity) << "\n";
    }
}

// Plugin lanes name their slot by position ("instrument" / "insert:N") because
// slot ids are reassigned on load.
void writeAutomation(const fs::path& dir, const Track& track) {
    std::ofstream lanes(dir / "automation.csv");
    lanes << "lane_id,kind,channel,name,start_beats,length_beats,slot,plugin_param\n";
    std::ofstream points(dir / "automation_points.csv");
    points << "lane_id,beat,value\n";
    for (const AutomationClip& lane : track.automation) {
        std::string kind = "volume";
        std::string slotRef;
        std::string pluginParam;
        if (lane.target == AutomationTarget::PitchBend) {
            kind = "pitch";
        } else if (lane.param == track.panParam) {
            kind = "pan";
        } else if (lane.param != track.volumeParam) {
            std::uint32_t pluginParamId = 0;
            const PluginSlot* slot = findPluginParamOwner(track, lane.param, &pluginParamId);
            if (!slot) continue;
            kind = "plugin";
            pluginParam = std::to_string(pluginParamId);
            if (track.instrument && slot == &*track.instrument) {
                slotRef = "instrument";
            } else {
                slotRef = "insert:" + std::to_string(slot - track.inserts.data());
            }
        }
        lanes << lane.id << "," << kind << "," << lane.channel << "," << csvEscape(lane.name)
              << "," << num(lane.startBeats) << "," << num(lane.lengthBeats) << "," << slotRef
              << "," << pluginParam << "\n";
        for (const AutomationPoint& point : lane.points) {
            points << lane.id << "," << num(point.beat) << "," << num(point.value) << "\n";
        }
    }
}

void writeBinary(const fs::path& path, const std::vector<std::uint8_t>& data) {    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
}

std::vector<std::uint8_t> readBinary(const fs::path& path) {
    std::vector<std::uint8_t> data;
    std::ifstream in(path, std::ios::binary);
    if (!in) return data;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0) return data;
    in.seekg(0, std::ios::beg);
    data.resize(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(data.data()), size);
    return data;
}

bool writeWav(const fs::path& path, const AudioClipData& data) {
    if (data.frameCount() == 0) return false;
    ma_encoder_config config = ma_encoder_config_init(
        ma_encoding_format_wav, ma_format_f32, static_cast<ma_uint32>(data.channels),
        static_cast<ma_uint32>(data.sampleRate));
    ma_encoder encoder;
    if (ma_encoder_init_file(path.string().c_str(), &config, &encoder) != MA_SUCCESS) {
        return false;
    }
    ma_uint64 written = 0;
    ma_encoder_write_pcm_frames(&encoder, data.samples.data(), data.frameCount(), &written);
    ma_encoder_uninit(&encoder);
    return true;
}

int trackFolderIndex(const fs::path& path) {
    const std::string name = path.filename().string();
    try {
        return std::stoi(name.substr(5));
    } catch (...) {
        return 0;
    }
}

double toDouble(const std::vector<std::string>& row, std::size_t index, double fallback) {
    if (index >= row.size()) return fallback;
    try {
        return std::stod(row[index]);
    } catch (...) {
        return fallback;
    }
}

int toInt(const std::vector<std::string>& row, std::size_t index, int fallback) {
    if (index >= row.size()) return fallback;
    try {
        return std::stoi(row[index]);
    } catch (...) {
        return fallback;
    }
}

using PendingStates = std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>>;

void writeTrackCsv(const fs::path& dir, const Track& track, const Project& project) {
    std::ofstream out(dir / "track.csv");
    out << "key,value\n";
    out << "name," << csvEscape(track.name) << "\n";
    out << "color," << track.color << "\n";
    out << "volume," << num(project.params().value(track.volumeParam)) << "\n";
    out << "pan," << num(project.params().value(track.panParam)) << "\n";
    out << "mute," << (project.params().value(track.muteParam) > 0.5f ? 1 : 0) << "\n";
    out << "solo," << (project.params().value(track.soloParam) > 0.5f ? 1 : 0) << "\n";
    // Routing is stored as the destination's 1-based track folder index, or 0
    // for the master bus, so it survives id reassignment on load.
    int outputIndex = 0;
    if (track.output != kMasterTrackId) {
        int index = 1;
        for (const Track& other : project.tracks()) {
            if (other.id == track.output) {
                outputIndex = index;
                break;
            }
            ++index;
        }
    }
    out << "output," << outputIndex << "\n";
}

void writeTrackPlugins(const fs::path& dir, const Project& project, const Track& track,
                       const Engine& engine) {
    std::ofstream out(dir / "plugins.csv");
    out << "kind,order,name,path,uid,pluginId,statefile,enabled\n";

    auto writeSlot = [&](const char* kind, int order, const PluginSlot& slot,
                         const std::string& stateFile) {
        out << kind << "," << order << "," << csvEscape(slot.name) << ","
            << csvEscape(slot.path) << "," << csvEscape(slot.uid) << ","
            << csvEscape(slot.pluginId) << "," << csvEscape(stateFile) << ","
            << (project.pluginEnabled(slot) ? 1 : 0) << "\n";
    };

    std::set<std::string> usedNames;
    auto stateFileName = [&](const PluginSlot& slot) {
        std::string base = sanitizeFileName(slot.name);
        if (base.size() > 64) base.resize(64);
        std::string file = base + ".bin";
        int suffix = 1;
        while (!usedNames.insert(file).second) {
            file = base + "_" + std::to_string(suffix++) + ".bin";
        }
        return file;
    };
    auto saveState = [&](const PluginSlot& slot) -> std::string {
        const std::string file = stateFileName(slot);
        std::vector<std::uint8_t> state;
        if (engine.pluginState(slot.id, state) && !state.empty()) {
            writeBinary(dir / file, state);
            return file;
        }
        return {};
    };

    if (track.instrument) {
        const PluginSlot& slot = *track.instrument;
        writeSlot("instrument", 0, slot, saveState(slot));
    }
    int order = 0;
    for (const PluginSlot& slot : track.inserts) {
        writeSlot("insert", order, slot, saveState(slot));
        ++order;
    }
}

void loadTrackPlugins(const fs::path& dir, TrackId trackId, Project& project,
                      PendingStates& pendingStates) {
    for (const auto& row : readCsv(dir / "plugins.csv")) {
        if (row.size() < 6) continue;
        PluginSlot slot;
        slot.id = project.allocId();
        slot.name = row[2];
        slot.path = row[3];
        slot.uid = row[4];
        slot.pluginId = row[5];
        // Older projects have no enabled column; their plugins load enabled.
        if (row.size() >= 8 && row[7] == "0") {
            project.ensurePluginEnabledParam(slot);
            project.params().setValue(slot.enabledParam, 0.0f);
        }
        if (row[0] == "instrument") {
            project.setInstrument(trackId, slot);
        } else if (row[0] == "insert") {
            project.addPlugin(trackId, slot);
        }
        if (row.size() >= 7 && !row[6].empty()) {
            std::vector<std::uint8_t> state = readBinary(dir / row[6]);
            if (!state.empty()) pendingStates.emplace_back(slot.id, std::move(state));
        }
    }
}

void loadAutomation(const fs::path& dir, TrackId trackId, Project& project) {
    std::map<std::string, std::vector<AutomationPoint>> lanePoints;
    for (const auto& row : readCsv(dir / "automation_points.csv")) {
        if (row.size() < 3) continue;
        AutomationPoint point;
        point.beat = toDouble(row, 1, 0.0);
        point.value = static_cast<float>(toDouble(row, 2, 0.0));
        lanePoints[row[0]].push_back(point);
    }

    for (const auto& row : readCsv(dir / "automation.csv")) {
        if (row.size() < 6) continue;
        const Track* track = project.findTrack(trackId);
        AutomationClip lane;
        lane.id = project.allocId();
        lane.target = row[1] == "pitch" ? AutomationTarget::PitchBend : AutomationTarget::Param;
        lane.channel = toInt(row, 2, 0);
        lane.startBeats = toDouble(row, 4, 0.0);
        lane.lengthBeats = toDouble(row, 5, 1.0);
        auto it = lanePoints.find(row[0]);
        if (it != lanePoints.end()) lane.points = std::move(it->second);
        if (row[1] == "plugin") {
            if (!track || row.size() < 8) continue;
            std::uint64_t slotId = 0;
            if (row[6] == "instrument") {
                if (track->instrument) slotId = track->instrument->id;
            } else if (row[6].rfind("insert:", 0) == 0) {
                const int index = std::atoi(row[6].c_str() + 7);
                if (index >= 0 && static_cast<std::size_t>(index) < track->inserts.size()) {
                    slotId = track->inserts[static_cast<std::size_t>(index)].id;
                }
            }
            if (slotId == 0) continue;
            const auto pluginParamId =
                static_cast<std::uint32_t>(std::strtoul(row[7].c_str(), nullptr, 10));
            lane.name = row[3];
            const float value = lane.points.empty() ? 0.0f : lane.points.front().value;
            lane.param = project.bindPluginParam(trackId, slotId, pluginParamId, lane.name, value);
            if (lane.param == kInvalidParamId) continue;
        } else if (row[1] == "pan") {
            lane.param = track ? track->panParam : kInvalidParamId;
            lane.name = "Pan";
        } else if (lane.target == AutomationTarget::Param) {
            lane.param = track ? track->volumeParam : kInvalidParamId;
            lane.name = "Volume";
        } else {
            lane.name = "Pitch Bend";
        }
        project.addAutomationClip(trackId, lane);
    }
}

} // namespace

bool saveProject(const Project& project, const Engine& engine, const std::string& directory,
                 std::string* error, bool reuseExistingAudio) {
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) {
        if (error) *error = ec.message();
        return false;
    }

    {
        std::ofstream out(fs::path(directory) / "project_settings.csv");
        if (!out) {
            if (error) *error = "could not write project_settings.csv";
            return false;
        }
        out << "key,value\n";
        out << "tempo," << num(project.tempoAt(0.0)) << "\n";
        for (const TempoChange& change : project.tempoChanges()) {
            out << "bpmmap," << num(change.positionBeats) << "," << num(change.bpm) << "\n";
        }
        for (const TimeSignature& ts : project.timeSignatures()) {
            out << "timesig," << num(ts.positionBeats) << "," << ts.numerator << ","
                << ts.denominator << "\n";
        }
        // Audio input routes are stored as the destination's 1-based track
        // folder index so they survive id reassignment on load.
        for (int channel = 0; channel < static_cast<int>(project.audioInputRoutes().size());
             ++channel) {
            const TrackId track = project.audioInputRoute(channel);
            if (track == 0) continue;
            int index = 1;
            int found = 0;
            for (const Track& other : project.tracks()) {
                if (other.id == track) {
                    found = index;
                    break;
                }
                ++index;
            }
            if (found > 0) out << "audioroute," << channel << "," << found << "\n";
        }
    }

    int index = 1;
    for (const Track& track : project.tracks()) {
        const fs::path trackDir = fs::path(directory) / ("track" + std::to_string(index++));
        fs::create_directories(trackDir, ec);

        writeTrackCsv(trackDir, track, project);
        writeTrackPlugins(trackDir, project, track, engine);

        std::ofstream out(trackDir / "clips.csv");
        out << "clip_id,name,type,file,start_beats,length_beats,offset_seconds\n";
        std::set<std::string> clipFiles;
        for (const Clip& clip : track.clips) {
            std::string file;
            if (clip.type == ClipType::Midi) {
                file = "midi_clip_" + std::to_string(clip.id) + ".csv";
                writeMidiClip(trackDir / file, clip);
            } else {
                file = "audio_clip_" + std::to_string(clip.id) + ".wav";
                const bool reuse = reuseExistingAudio && fs::exists(trackDir / file, ec);
                if (!reuse) {
                    if (std::shared_ptr<const AudioClipData> data = engine.asset(clip.source)) {
                        writeWav(trackDir / file, *data);
                    }
                }
            }
            clipFiles.insert(file);
            out << clip.id << "," << csvEscape(clip.name) << ","
                << (clip.type == ClipType::Midi ? "midi" : "audio") << "," << csvEscape(file) << ","
                << num(clip.startBeats) << "," << num(clip.lengthBeats) << ","
                << num(clip.offsetSeconds) << "\n";
        }

        writeAutomation(trackDir, track);
        out.close();

        for (const auto& entry : fs::directory_iterator(trackDir, ec)) {
            const std::string name = entry.path().filename().string();
            const bool clipFile =
                (name.rfind("audio_clip_", 0) == 0 && entry.path().extension() == ".wav") ||
                (name.rfind("midi_clip_", 0) == 0 && entry.path().extension() == ".csv");
            if (clipFile && clipFiles.count(name) == 0) fs::remove(entry.path(), ec);
        }
    }

    // Drop trackN folders beyond the current track count (left by an earlier
    // save with more tracks); loading would otherwise resurrect them.
    const int trackCount = static_cast<int>(project.tracks().size());
    std::vector<fs::path> staleTracks;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        const std::string name = entry.path().filename().string();
        if (!entry.is_directory() || name.rfind("track", 0) != 0 || name.size() <= 5) continue;
        if (name.find_first_not_of("0123456789", 5) != std::string::npos) continue;
        if (trackFolderIndex(entry.path()) > trackCount) staleTracks.push_back(entry.path());
    }
    for (const fs::path& path : staleTracks) fs::remove_all(path, ec);

    {
        const fs::path masterDir = fs::path(directory) / "master";
        fs::create_directories(masterDir, ec);
        writeTrackCsv(masterDir, project.master(), project);
        writeTrackPlugins(masterDir, project, project.master(), engine);
        writeAutomation(masterDir, project.master());
    }

    return true;
}

bool loadProject(Project& project, Engine& engine, const std::string& directory,
                 std::string* error) {
    if (!fs::is_directory(directory)) {
        if (error) *error = "not a directory: " + directory;
        return false;
    }

    double tempo = 120.0;
    std::vector<TempoChange> tempoChanges;
    std::vector<TimeSignature> timeSignatures;
    std::vector<std::pair<int, int>> pendingAudioRoutes;
    for (const auto& row : readCsv(fs::path(directory) / "project_settings.csv")) {
        if (row.size() >= 2 && row[0] == "tempo") {
            tempo = toDouble(row, 1, tempo);
        } else if (row.size() >= 3 && row[0] == "audioroute") {
            pendingAudioRoutes.emplace_back(toInt(row, 1, -1), toInt(row, 2, 0));
        } else if (row.size() >= 3 && row[0] == "bpmmap") {
            TempoChange change;
            change.positionBeats = toDouble(row, 1, 0.0);
            change.bpm = toDouble(row, 2, 120.0);
            tempoChanges.push_back(change);
        } else if (row.size() >= 4 && row[0] == "timesig") {
            TimeSignature ts;
            ts.positionBeats = toDouble(row, 1, 0.0);
            ts.numerator = toInt(row, 2, 4);
            ts.denominator = toInt(row, 3, 4);
            timeSignatures.push_back(ts);
        }
    }

    std::vector<fs::path> trackDirs;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (!entry.is_directory()) continue;
        const std::string name = entry.path().filename().string();
        if (name.rfind("track", 0) == 0) trackDirs.push_back(entry.path());
    }
    std::sort(trackDirs.begin(), trackDirs.end(),
              [](const fs::path& a, const fs::path& b) {
                  return trackFolderIndex(a) < trackFolderIndex(b);
              });

    project.clear();
    if (!timeSignatures.empty()) project.resetTimeSignatures(std::move(timeSignatures));
    if (!tempoChanges.empty()) {
        project.resetTempoChanges(std::move(tempoChanges));
    } else {
        project.setTempo(0.0, tempo);
    }
    project.transport().tempo.store(project.tempoAt(0.0));

    std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> pendingStates;
    std::vector<TrackId> loadedTrackIds;
    std::vector<std::pair<TrackId, int>> pendingRouting;

    for (const fs::path& trackDir : trackDirs) {
        std::string trackName = "Track";
        float volume = 1.0f;
        float pan = 0.0f;
        int color = -1;
        int outputIndex = 0;
        float mute = 0.0f;
        float solo = 0.0f;
        for (const auto& row : readCsv(trackDir / "track.csv")) {
            if (row.size() < 2) continue;
            if (row[0] == "name") trackName = row[1];
            else if (row[0] == "volume") volume = static_cast<float>(toDouble(row, 1, 1.0));
            else if (row[0] == "pan") pan = static_cast<float>(toDouble(row, 1, 0.0));
            else if (row[0] == "color") color = toInt(row, 1, -1);
            else if (row[0] == "output") outputIndex = toInt(row, 1, 0);
            else if (row[0] == "mute") mute = static_cast<float>(toDouble(row, 1, 0.0));
            else if (row[0] == "solo") solo = static_cast<float>(toDouble(row, 1, 0.0));
        }

        const TrackId trackId = project.addTrack(trackName);
        loadedTrackIds.push_back(trackId);
        pendingRouting.emplace_back(trackId, outputIndex);
        if (const Track* track = project.findTrack(trackId)) {
            project.params().setValue(track->volumeParam, volume);
            project.params().setValue(track->panParam, pan);
            project.params().setValue(track->muteParam, mute);
            project.params().setValue(track->soloParam, solo);
            if (color >= 0) project.setTrackColor(trackId, color);
        }

        loadTrackPlugins(trackDir, trackId, project, pendingStates);

        for (const auto& row : readCsv(trackDir / "clips.csv")) {
            if (row.size() < 6) continue;
            Clip clip;
            clip.id = project.allocId();
            clip.name = row[1];
            clip.type = row[2] == "midi" ? ClipType::Midi : ClipType::Audio;
            clip.startBeats = toDouble(row, 4, 0.0);
            clip.lengthBeats = toDouble(row, 5, 1.0);
            if (row.size() >= 7) clip.offsetSeconds = toDouble(row, 6, 0.0);

            if (clip.type == ClipType::Midi) {
                for (const auto& noteRow : readCsv(trackDir / row[3])) {
                    if (noteRow.size() < 5) continue;
                    MidiNote note;
                    note.id = project.allocId();
                    note.pitch = toInt(noteRow, 1, 60);
                    note.startBeats = toDouble(noteRow, 2, 0.0);
                    note.lengthBeats = toDouble(noteRow, 3, 0.25);
                    note.velocity = static_cast<float>(toDouble(noteRow, 4, 1.0));
                    clip.notes.push_back(note);
                }
            } else {
                const std::string wavPath = (trackDir / row[3]).string();
                if (engine.loadFileAsset(wavPath)) clip.source = wavPath;
            }

            project.addClip(trackId, clip);
        }

        loadAutomation(trackDir, trackId, project);
    }

    if (project.tracks().empty()) {
        project.addTrack("Track 1");
    }

    const fs::path masterDir = fs::path(directory) / "master";
    if (fs::is_directory(masterDir)) {
        for (const auto& row : readCsv(masterDir / "track.csv")) {
            if (row.size() >= 2 && row[0] == "volume") {
                project.params().setValue(project.master().volumeParam,
                                          static_cast<float>(toDouble(row, 1, 1.0)));
            } else if (row.size() >= 2 && row[0] == "pan") {
                project.params().setValue(project.master().panParam,
                                          static_cast<float>(toDouble(row, 1, 0.0)));
            } else if (row.size() >= 2 && row[0] == "mute") {
                project.params().setValue(project.master().muteParam,
                                          static_cast<float>(toDouble(row, 1, 0.0)));
            }
        }
        loadTrackPlugins(masterDir, kMasterTrackId, project, pendingStates);
        loadAutomation(masterDir, kMasterTrackId, project);
    }

    // Apply routing now that every track id is known. Indices out of range, or
    // edges that would close a cycle, are ignored (leaving the track on master).
    for (const auto& entry : pendingRouting) {
        const int index = entry.second;
        if (index <= 0 || index > static_cast<int>(loadedTrackIds.size())) continue;
        project.setTrackOutput(entry.first, loadedTrackIds[static_cast<std::size_t>(index - 1)]);
    }

    for (const auto& entry : pendingAudioRoutes) {
        const int channel = entry.first;
        const int index = entry.second;
        if (channel < 0 || index <= 0 || index > static_cast<int>(loadedTrackIds.size())) continue;
        project.setAudioInputRoute(channel, loadedTrackIds[static_cast<std::size_t>(index - 1)]);
    }

    // Instances must exist before their saved state can be applied.
    engine.rebuildPlan(project);
    for (const auto& entry : pendingStates) {
        engine.setPluginState(entry.first, entry.second);
    }

    return true;
}

} // namespace mxr
