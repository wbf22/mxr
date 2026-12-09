#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/Project.h"
#include "core/UndoStack.h"
#include "core/commands/AddAutomationClipCommand.h"
#include "core/commands/AddClipCommand.h"
#include "core/commands/AddMidiNoteCommand.h"
#include "core/commands/AddPluginCommand.h"
#include "core/commands/AddPluginAutomationCommand.h"
#include "core/commands/AddTrackCommand.h"
#include "core/commands/CompoundCommand.h"
#include "core/commands/DuplicateTrackCommand.h"
#include "core/commands/MoveClipCommand.h"
#include "core/commands/RemoveClipCommand.h"
#include "core/commands/RemoveAutomationClipCommand.h"
#include "core/commands/RemoveMidiNoteCommand.h"
#include "core/commands/RemovePluginCommand.h"
#include "core/commands/RemoveTrackCommand.h"
#include "core/commands/SetClipCommand.h"
#include "core/commands/SetAutomationClipCommand.h"
#include "core/commands/SetInstrumentCommand.h"
#include "core/commands/SetParamCommand.h"
#include "core/commands/SetTempoCommand.h"
#include "core/commands/SetTimeSignatureCommand.h"
#include "core/commands/SetTrackColorCommand.h"
#include "core/commands/SetTrackNameCommand.h"
#include "core/commands/SetAudioInputRouteCommand.h"
#include "core/commands/SetTrackOutputCommand.h"
#include "engine/AudioAsset.h"
#include "engine/Engine.h"
#include "engine/LatencyPaths.h"
#include "engine/ProjectIO.h"

using namespace mxr;

TEST_CASE("parameter store creates, clamps and looks up") {
    ParameterStore store;
    const ParamId id = store.create("Gain", ParamType::Float, {0.0f, 1.0f}, 2.0f);

    CHECK(id == 1);
    CHECK(store.value(id) == doctest::Approx(1.0f));
    CHECK(store.size() == 1);

    store.setValue(id, -5.0f);
    CHECK(store.value(id) == doctest::Approx(0.0f));
    store.setValue(id, 0.25f);
    CHECK(store.value(id) == doctest::Approx(0.25f));

    CHECK(store.find(kInvalidParamId) == nullptr);
    CHECK(store.find(999) == nullptr);
}

TEST_CASE("undo and redo restore parameter values") {
    Project project;
    const ParamId id = project.params().create("Gain", ParamType::Float, {0.0f, 1.0f}, 0.5f);

    UndoStack undo(project);
    CHECK_FALSE(undo.canUndo());
    CHECK_FALSE(undo.canRedo());

    undo.perform(std::make_unique<SetParamCommand>(id, 0.25f));
    CHECK(project.params().value(id) == doctest::Approx(0.25f));
    CHECK(undo.canUndo());

    undo.undo();
    CHECK(project.params().value(id) == doctest::Approx(0.5f));
    CHECK(undo.canRedo());

    undo.redo();
    CHECK(project.params().value(id) == doctest::Approx(0.25f));
}

TEST_CASE("new action clears the redo stack") {
    Project project;
    const ParamId id = project.params().create("Gain", ParamType::Float, {0.0f, 1.0f}, 0.5f);

    UndoStack undo(project);
    undo.perform(std::make_unique<SetParamCommand>(id, 0.25f));
    undo.undo();
    CHECK(undo.canRedo());

    undo.perform(std::make_unique<SetParamCommand>(id, 0.1f));
    CHECK_FALSE(undo.canRedo());
    CHECK(project.params().value(id) == doctest::Approx(0.1f));
}

TEST_CASE("undo stack respects its limit") {
    Project project;
    const ParamId id = project.params().create("Gain", ParamType::Float, {0.0f, 1.0f}, 0.0f);

    UndoStack undo(project, 2);
    undo.perform(std::make_unique<SetParamCommand>(id, 0.1f));
    undo.perform(std::make_unique<SetParamCommand>(id, 0.2f));
    undo.perform(std::make_unique<SetParamCommand>(id, 0.3f));

    CHECK(undo.undoDepth() == 2);
}

TEST_CASE("a new project starts with one track") {
    Project project;
    REQUIRE(project.tracks().size() == 1);
    CHECK(project.tracks().front().id != 0);
}

TEST_CASE("every project has a master bus") {
    Project project;
    const Track& master = project.master();
    CHECK(master.id == kMasterTrackId);
    CHECK(master.name == "Master");
    CHECK(master.volumeParam != kInvalidParamId);

    // Reachable through findTrack, but never part of the normal track list.
    CHECK(project.findTrack(kMasterTrackId) == &project.master());

    // The master bus has no clips.
    Clip clip;
    clip.name = "Audio";
    CHECK_FALSE(project.addClip(kMasterTrackId, clip));
    CHECK(master.clips.empty());
}

TEST_CASE("master inserts are stored like a track's") {
    Project project;
    PluginSlot slot;
    slot.id = project.allocId();
    slot.name = "Reverb";

    CHECK(project.addPlugin(kMasterTrackId, slot));
    REQUIRE(project.master().inserts.size() == 1);
    CHECK(project.master().inserts.front().id == slot.id);
    CHECK(project.movePlugin(kMasterTrackId, slot.id, 0));
    CHECK(project.removePlugin(kMasterTrackId, slot.id));
    CHECK(project.master().inserts.empty());
}

TEST_CASE("plugin slots get an enabled param that bypass toggles undoably") {
    Project project;
    const TrackId trackId = project.tracks().front().id;
    UndoStack undo(project);

    PluginSlot slot;
    slot.id = project.allocId();
    slot.name = "Chorus";
    undo.perform(std::make_unique<AddPluginCommand>(trackId, slot));
    const PluginSlot* added = project.findPlugin(trackId, slot.id);
    REQUIRE(added);
    const ParamId enabled = added->enabledParam;
    REQUIRE(enabled != kInvalidParamId);
    CHECK(project.pluginEnabled(*added));

    undo.perform(std::make_unique<SetParamCommand>(enabled, 0.0f, "Disable plugin"));
    CHECK_FALSE(project.pluginEnabled(*project.findPlugin(trackId, slot.id)));
    undo.undo();
    CHECK(project.pluginEnabled(*project.findPlugin(trackId, slot.id)));

    // Redoing the add keeps the same param, so a redone bypass still applies.
    undo.redo();
    undo.undo();
    undo.undo();
    CHECK(project.findPlugin(trackId, slot.id) == nullptr);
    undo.redo();
    REQUIRE(project.findPlugin(trackId, slot.id));
    CHECK(project.findPlugin(trackId, slot.id)->enabledParam == enabled);
    undo.redo();
    CHECK_FALSE(project.pluginEnabled(*project.findPlugin(trackId, slot.id)));
}

TEST_CASE("a slot without an enabled param counts as enabled") {
    Project project;
    PluginSlot slot;
    CHECK(project.pluginEnabled(slot));
}

TEST_CASE("clearing a project resets the master bus") {
    Project project;
    PluginSlot slot;
    slot.id = project.allocId();
    slot.name = "Delay";
    project.addPlugin(kMasterTrackId, slot);
    REQUIRE(project.master().inserts.size() == 1);

    project.clear();
    CHECK(project.master().inserts.empty());
    CHECK(project.master().id == kMasterTrackId);
    CHECK(project.master().volumeParam != kInvalidParamId);
    CHECK(project.params().value(project.master().volumeParam) == doctest::Approx(1.0f));
}

TEST_CASE("adding a clip is undoable and keeps its id across redo") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.name = "Audio";
    clip.startBeats = 2.0;
    auto command = std::make_unique<AddClipCommand>(trackId, clip);
    AddClipCommand* raw = command.get();
    undo.perform(std::move(command));

    REQUIRE(project.findTrack(trackId)->clips.size() == 1);
    const ClipId clipId = raw->clipId();
    CHECK(project.findClip(trackId, clipId) != nullptr);
    CHECK(project.findClip(trackId, clipId)->startBeats == doctest::Approx(2.0));

    undo.undo();
    CHECK(project.findTrack(trackId)->clips.empty());

    undo.redo();
    REQUIRE(project.findTrack(trackId)->clips.size() == 1);
    CHECK(project.findClip(trackId, clipId) != nullptr);
}

TEST_CASE("moving a clip is undoable") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.startBeats = 1.0;
    undo.perform(std::make_unique<AddClipCommand>(trackId, clip));
    const ClipId clipId = project.findTrack(trackId)->clips.front().id;

    undo.perform(std::make_unique<MoveClipCommand>(clipId, trackId, 8.0));
    CHECK(project.findClip(trackId, clipId)->startBeats == doctest::Approx(8.0));

    undo.undo();
    CHECK(project.findClip(trackId, clipId)->startBeats == doctest::Approx(1.0));

    undo.redo();
    CHECK(project.findClip(trackId, clipId)->startBeats == doctest::Approx(8.0));
}

TEST_CASE("removing a clip is undoable") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.name = "Audio";
    clip.startBeats = 3.0;
    undo.perform(std::make_unique<AddClipCommand>(trackId, clip));
    const ClipId clipId = project.findTrack(trackId)->clips.front().id;

    undo.perform(std::make_unique<RemoveClipCommand>(trackId, clipId));
    CHECK(project.findClip(trackId, clipId) == nullptr);

    undo.undo();
    REQUIRE(project.findClip(trackId, clipId) != nullptr);
    CHECK(project.findClip(trackId, clipId)->startBeats == doctest::Approx(3.0));
    CHECK(project.findClip(trackId, clipId)->name == "Audio");
}

TEST_CASE("adding a midi note to a clip is undoable") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.type = ClipType::Midi;
    clip.name = "MIDI";
    auto addClip = std::make_unique<AddClipCommand>(trackId, clip);
    AddClipCommand* addClipRaw = addClip.get();
    undo.perform(std::move(addClip));
    const ClipId clipId = addClipRaw->clipId();

    MidiNote note;
    note.pitch = 64;
    note.startBeats = 1.0;
    note.lengthBeats = 0.25;
    auto addNote = std::make_unique<AddMidiNoteCommand>(trackId, clipId, note);
    AddMidiNoteCommand* addNoteRaw = addNote.get();
    undo.perform(std::move(addNote));

    const MidiNote* stored = project.findMidiNote(trackId, clipId, addNoteRaw->noteId());
    REQUIRE(stored != nullptr);
    CHECK(stored->pitch == 64);
    CHECK(stored->startBeats == doctest::Approx(1.0));
    CHECK(addNoteRaw->noteId() != 0);

    undo.undo();
    CHECK(project.findMidiNote(trackId, clipId, addNoteRaw->noteId()) == nullptr);

    undo.redo();
    CHECK(project.findMidiNote(trackId, clipId, addNoteRaw->noteId()) != nullptr);
}

TEST_CASE("removing a midi note is undoable") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.type = ClipType::Midi;
    undo.perform(std::make_unique<AddClipCommand>(trackId, clip));
    const ClipId clipId = project.findTrack(trackId)->clips.front().id;

    MidiNote note;
    note.pitch = 60;
    note.startBeats = 0.5;
    auto addNote = std::make_unique<AddMidiNoteCommand>(trackId, clipId, note);
    AddMidiNoteCommand* addNoteRaw = addNote.get();
    undo.perform(std::move(addNote));
    const std::uint64_t noteId = addNoteRaw->noteId();

    undo.perform(std::make_unique<RemoveMidiNoteCommand>(trackId, clipId, noteId));
    CHECK(project.findMidiNote(trackId, clipId, noteId) == nullptr);

    undo.undo();
    REQUIRE(project.findMidiNote(trackId, clipId, noteId) != nullptr);
    CHECK(project.findMidiNote(trackId, clipId, noteId)->pitch == 60);
    CHECK(project.findMidiNote(trackId, clipId, noteId)->startBeats == doctest::Approx(0.5));
}

TEST_CASE("trimming a clip is undoable and redoable") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.startBeats = 2.0;
    clip.lengthBeats = 4.0;
    undo.perform(std::make_unique<AddClipCommand>(trackId, clip));
    const ClipId clipId = project.findTrack(trackId)->clips.front().id;

    Clip trimmed = *project.findClip(trackId, clipId);
    trimmed.startBeats = 3.0;
    trimmed.lengthBeats = 2.0;
    trimmed.offsetSeconds = 1.5;
    undo.perform(std::make_unique<SetClipCommand>(trackId, trimmed));
    const Clip* result = project.findClip(trackId, clipId);
    REQUIRE(result != nullptr);
    CHECK(result->startBeats == doctest::Approx(3.0));
    CHECK(result->lengthBeats == doctest::Approx(2.0));
    CHECK(result->offsetSeconds == doctest::Approx(1.5));

    undo.undo();
    const Clip* restored = project.findClip(trackId, clipId);
    REQUIRE(restored != nullptr);
    CHECK(restored->startBeats == doctest::Approx(2.0));
    CHECK(restored->lengthBeats == doctest::Approx(4.0));
    CHECK(restored->offsetSeconds == doctest::Approx(0.0));

    undo.redo();
    CHECK(project.findClip(trackId, clipId)->startBeats == doctest::Approx(3.0));
}

TEST_CASE("setting a track instrument is undoable") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    PluginSlot slot;
    slot.id = project.allocId();
    slot.pluginId = "vst3:synth";
    slot.name = "Synth";

    undo.perform(std::make_unique<SetInstrumentCommand>(trackId, slot));
    REQUIRE(project.findInstrument(trackId) != nullptr);
    CHECK(project.findInstrument(trackId)->name == "Synth");

    undo.undo();
    CHECK(project.findInstrument(trackId) == nullptr);

    undo.redo();
    REQUIRE(project.findInstrument(trackId) != nullptr);
    CHECK(project.findInstrument(trackId)->pluginId == "vst3:synth");
}

TEST_CASE("replacing and clearing an instrument is undoable") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    PluginSlot first;
    first.id = project.allocId();
    first.name = "First";
    PluginSlot second;
    second.id = project.allocId();
    second.name = "Second";

    undo.perform(std::make_unique<SetInstrumentCommand>(trackId, first));
    undo.perform(std::make_unique<SetInstrumentCommand>(trackId, second));
    REQUIRE(project.findInstrument(trackId) != nullptr);
    CHECK(project.findInstrument(trackId)->name == "Second");

    undo.undo();
    REQUIRE(project.findInstrument(trackId) != nullptr);
    CHECK(project.findInstrument(trackId)->name == "First");

    undo.perform(std::make_unique<SetInstrumentCommand>(trackId, std::nullopt));
    CHECK(project.findInstrument(trackId) == nullptr);

    undo.undo();
    REQUIRE(project.findInstrument(trackId) != nullptr);
    CHECK(project.findInstrument(trackId)->name == "First");
}

TEST_CASE("structural changes bump the project revision") {
    Project project;
    const TrackId trackId = project.tracks().front().id;
    const std::uint64_t before = project.revision();

    Clip clip;
    project.addClip(trackId, clip);
    CHECK(project.revision() > before);
}

TEST_CASE("tone assets are cached and sized correctly") {
    AssetLibrary library;

    const std::string key = library.createTone(2.0, 440.0, 48000.0);
    CHECK(key == "tone:2.00:440.0");
    CHECK(library.createTone(2.0, 440.0, 48000.0) == key);

    auto data = library.get(key);
    REQUIRE(data != nullptr);
    CHECK(data->channels == 2);
    CHECK(data->frameCount() == 96000);
    CHECK(library.durationSeconds(key) == doctest::Approx(2.0));
}

TEST_CASE("loading a missing file fails cleanly") {
    AssetLibrary library;
    CHECK_FALSE(library.loadFile("/definitely/not/here.wav", 48000.0));
    CHECK(library.get("/definitely/not/here.wav") == nullptr);
}

TEST_CASE("clips carry their asset source through commands") {
    Project project;
    const TrackId trackId = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.source = "tone:1.00:220.0";
    undo.perform(std::make_unique<AddClipCommand>(trackId, clip));

    REQUIRE(project.tracks().front().clips.size() == 1);
    CHECK(project.tracks().front().clips.front().source == "tone:1.00:220.0");

    undo.undo();
    undo.redo();
    REQUIRE(project.tracks().front().clips.size() == 1);
    CHECK(project.tracks().front().clips.front().source == "tone:1.00:220.0");
}

namespace {

void writeWav(const std::string& path, int sampleRate, int numSamples) {
    std::vector<std::int16_t> pcm(static_cast<std::size_t>(numSamples));
    for (int i = 0; i < numSamples; ++i) {
        pcm[i] = static_cast<std::int16_t>(10000.0 * std::sin(2.0 * 3.14159265 * 440.0 * i / sampleRate));
    }

    std::ofstream file(path, std::ios::binary);
    const auto w32 = [&](std::uint32_t v) { file.write(reinterpret_cast<const char*>(&v), 4); };
    const auto w16 = [&](std::uint16_t v) { file.write(reinterpret_cast<const char*>(&v), 2); };

    const std::uint32_t dataSize = static_cast<std::uint32_t>(numSamples) * 2;
    file.write("RIFF", 4);
    w32(36 + dataSize);
    file.write("WAVE", 4);
    file.write("fmt ", 4);
    w32(16);
    w16(1);
    w16(1);
    w32(static_cast<std::uint32_t>(sampleRate));
    w32(static_cast<std::uint32_t>(sampleRate) * 2);
    w16(2);
    w16(16);
    file.write("data", 4);
    w32(dataSize);
    file.write(reinterpret_cast<const char*>(pcm.data()), dataSize);
}

} // namespace

TEST_CASE("decoding a wav file yields samples") {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "mxr_test_tone.wav";
    writeWav(path.string(), 44100, 100);

    AssetLibrary library;
    REQUIRE(library.loadFile(path.string(), 44100.0));

    auto data = library.get(path.string());
    REQUIRE(data != nullptr);
    CHECK(data->channels == 2);
    CHECK(data->frameCount() == 100);

    std::filesystem::remove(path);
}

TEST_CASE("adding a track creates a volume param and is undoable") {
    Project project;
    UndoStack undo(project);
    REQUIRE(project.tracks().size() == 1);

    const TrackId id = project.allocId();
    undo.perform(std::make_unique<AddTrackCommand>(id, "Track 2"));

    REQUIRE(project.tracks().size() == 2);
    const Track* track = project.findTrack(id);
    REQUIRE(track != nullptr);
    CHECK(track->volumeParam != kInvalidParamId);
    CHECK(project.params().value(track->volumeParam) == doctest::Approx(1.0f));

    undo.undo();
    CHECK(project.tracks().size() == 1);
    CHECK(project.findTrack(id) == nullptr);

    undo.redo();
    REQUIRE(project.tracks().size() == 2);
    CHECK(project.findTrack(id) != nullptr);
}

TEST_CASE("track mute and solo params default off and toggle undoably") {
    Project project;
    UndoStack undo(project);

    const Track* track = &project.tracks().front();
    REQUIRE(track->muteParam != kInvalidParamId);
    REQUIRE(track->soloParam != kInvalidParamId);
    CHECK(project.params().value(track->muteParam) == doctest::Approx(0.0f));
    CHECK(project.params().value(track->soloParam) == doctest::Approx(0.0f));

    const ParamId mute = track->muteParam;
    undo.perform(std::make_unique<SetParamCommand>(mute, 1.0f, "Mute track"));
    CHECK(project.params().value(mute) == doctest::Approx(1.0f));
    CHECK(project.params().find(mute)->type == ParamType::Bool);

    undo.undo();
    CHECK(project.params().value(mute) == doctest::Approx(0.0f));

    undo.redo();
    CHECK(project.params().value(mute) == doctest::Approx(1.0f));

    // The master bus can be muted but is never soloed.
    CHECK(project.master().muteParam != kInvalidParamId);
    CHECK(project.master().soloParam == kInvalidParamId);
}

TEST_CASE("duplicating a track gives fresh mute/solo params") {
    Project project;
    UndoStack undo(project);
    const TrackId source = project.tracks().front().id;

    Track copy = *project.findTrack(source);
    copy.id = project.allocId();
    copy.name = "Track 1 copy";
    undo.perform(std::make_unique<DuplicateTrackCommand>(copy, 1, 1.0f));

    const Track* sourceTrack = project.findTrack(source);
    const Track* duplicated = project.findTrack(copy.id);
    REQUIRE(duplicated != nullptr);
    CHECK(duplicated->muteParam != sourceTrack->muteParam);
    CHECK(duplicated->soloParam != sourceTrack->soloParam);
    CHECK(project.params().value(duplicated->muteParam) == doctest::Approx(0.0f));
    CHECK(project.params().value(duplicated->soloParam) == doctest::Approx(0.0f));
}

TEST_CASE("renaming a track is undoable and redoable") {
    Project project;
    UndoStack undo(project);
    const TrackId id = project.tracks().front().id;
    REQUIRE(project.findTrack(id)->name == "Track 1");

    undo.perform(std::make_unique<SetTrackNameCommand>(id, "Drums"));
    CHECK(project.findTrack(id)->name == "Drums");

    undo.undo();
    CHECK(project.findTrack(id)->name == "Track 1");

    undo.redo();
    CHECK(project.findTrack(id)->name == "Drums");

    CHECK(project.setTrackName(id, "Drums") == false);
}

TEST_CASE("changing a track color is undoable and redoable") {
    Project project;
    UndoStack undo(project);
    const TrackId id = project.tracks().front().id;
    const int original = project.findTrack(id)->color;

    const int next = (original + 1) % kTrackColorCount;
    undo.perform(std::make_unique<SetTrackColorCommand>(id, next));
    CHECK(project.findTrack(id)->color == next);

    undo.undo();
    CHECK(project.findTrack(id)->color == original);

    undo.redo();
    CHECK(project.findTrack(id)->color == next);

    CHECK(project.setTrackColor(id, next) == false);
}

TEST_CASE("new tracks cycle through the color palette") {
    Project project;
    const int first = project.tracks().front().color;
    const TrackId second = project.addTrack("Track 2");
    CHECK(project.findTrack(second)->color == (first + 1) % kTrackColorCount);
}

TEST_CASE("removing a track is undoable and restores its position") {
    Project project;
    UndoStack undo(project);

    const TrackId track2 = project.allocId();
    undo.perform(std::make_unique<AddTrackCommand>(track2, "Track 2"));
    REQUIRE(project.tracks().size() == 2);

    Clip clip;
    clip.startBeats = 2.0;
    undo.perform(std::make_unique<AddClipCommand>(track2, clip));
    const ClipId clipId = project.findTrack(track2)->clips.front().id;

    undo.perform(std::make_unique<RemoveTrackCommand>(track2));
    REQUIRE(project.tracks().size() == 1);
    CHECK(project.findTrack(track2) == nullptr);

    undo.undo();
    REQUIRE(project.tracks().size() == 2);
    CHECK(project.tracks()[1].id == track2); // restored at its original index
    REQUIRE(project.findClip(track2, clipId) != nullptr);

    undo.redo();
    CHECK(project.findTrack(track2) == nullptr);
}

TEST_CASE("tracks route to the master bus by default") {
    Project project;
    CHECK(project.tracks().front().output == kMasterTrackId);
    const TrackId second = project.addTrack("Track 2");
    CHECK(project.findTrack(second)->output == kMasterTrackId);
}

TEST_CASE("routing a track output is undoable") {
    Project project;
    const TrackId track1 = project.tracks().front().id;
    const TrackId track2 = project.addTrack("Track 2");

    UndoStack undo(project);
    undo.perform(std::make_unique<SetTrackOutputCommand>(track1, track2));
    CHECK(project.findTrack(track1)->output == track2);

    undo.undo();
    CHECK(project.findTrack(track1)->output == kMasterTrackId);

    undo.redo();
    CHECK(project.findTrack(track1)->output == track2);
}

TEST_CASE("audio input routes map channels to tracks and are undoable") {
    Project project;
    const TrackId track1 = project.tracks().front().id;
    const TrackId track2 = project.addTrack("Track 2");

    CHECK(project.audioInputRoute(0) == 0);
    CHECK(project.audioInputRoutes().empty());

    UndoStack undo(project);
    undo.perform(std::make_unique<SetAudioInputRouteCommand>(0, track1));
    undo.perform(std::make_unique<SetAudioInputRouteCommand>(1, track2));
    CHECK(project.audioInputRoute(0) == track1);
    CHECK(project.audioInputRoute(1) == track2);

    undo.undo();
    CHECK(project.audioInputRoute(1) == 0);
    CHECK(project.audioInputRoute(0) == track1);

    undo.redo();
    CHECK(project.audioInputRoute(1) == track2);

    // Clearing a channel and rejecting unknown tracks.
    CHECK(project.setAudioInputRoute(1, 0));
    CHECK(project.audioInputRoute(1) == 0);
    CHECK_FALSE(project.setAudioInputRoute(2, project.allocId()));
    CHECK(project.audioInputRoute(2) == 0);
}

TEST_CASE("removing a track clears its audio input routes") {
    Project project;
    const TrackId track1 = project.tracks().front().id;
    const TrackId track2 = project.addTrack("Track 2");
    project.setAudioInputRoute(0, track1);
    project.setAudioInputRoute(1, track2);

    UndoStack undo(project);
    undo.perform(std::make_unique<RemoveTrackCommand>(track2));
    CHECK(project.audioInputRoute(1) == 0);
    CHECK(project.audioInputRoute(0) == track1);

    undo.undo();
    CHECK(project.audioInputRoute(1) == track2);
    CHECK(project.audioInputRoute(0) == track1);

    undo.redo();
    CHECK(project.audioInputRoute(1) == 0);
}

TEST_CASE("routing rejects self and feedback cycles") {
    Project project;
    const TrackId track1 = project.tracks().front().id;
    const TrackId track2 = project.addTrack("Track 2");
    const TrackId track3 = project.addTrack("Track 3");

    CHECK_FALSE(project.setTrackOutput(track1, track1));
    CHECK_FALSE(project.setTrackOutput(track1, 0));
    CHECK_FALSE(project.setTrackOutput(track1, project.allocId()));

    CHECK(project.setTrackOutput(track1, track2));
    CHECK(project.setTrackOutput(track2, track3));
    CHECK_FALSE(project.canRoute(track3, track1));
    CHECK_FALSE(project.setTrackOutput(track3, track1));
    CHECK(project.findTrack(track3)->output == kMasterTrackId);
}

TEST_CASE("removing a track reroutes its inputs to the master and restores on undo") {
    Project project;
    const TrackId track1 = project.tracks().front().id;
    const TrackId track2 = project.addTrack("Track 2");

    UndoStack undo(project);
    undo.perform(std::make_unique<SetTrackOutputCommand>(track1, track2));
    CHECK(project.findTrack(track1)->output == track2);

    undo.perform(std::make_unique<RemoveTrackCommand>(track2));
    CHECK(project.findTrack(track2) == nullptr);
    CHECK(project.findTrack(track1)->output == kMasterTrackId);

    undo.undo();
    REQUIRE(project.findTrack(track2) != nullptr);
    CHECK(project.findTrack(track1)->output == track2);
}

TEST_CASE("duplicating a track copies clips with fresh ids and is undoable") {
    Project project;
    UndoStack undo(project);
    const TrackId source = project.tracks().front().id;

    Clip clip;
    clip.startBeats = 1.0;
    undo.perform(std::make_unique<AddClipCommand>(source, clip));
    const ClipId sourceClip = project.findTrack(source)->clips.front().id;

    Track copy = *project.findTrack(source);
    copy.id = project.allocId();
    copy.name = "Track 1 copy";
    for (Clip& copiedClip : copy.clips) copiedClip.id = project.allocId();

    undo.perform(std::make_unique<DuplicateTrackCommand>(copy, 1, 0.5f));
    REQUIRE(project.tracks().size() == 2);
    CHECK(project.tracks()[1].id == copy.id);

    const Track* duplicated = project.findTrack(copy.id);
    REQUIRE(duplicated != nullptr);
    REQUIRE(duplicated->clips.size() == 1);
    CHECK(duplicated->clips.front().id != sourceClip);
    CHECK(duplicated->clips.front().startBeats == doctest::Approx(1.0));
    CHECK(duplicated->volumeParam != project.findTrack(source)->volumeParam);
    CHECK(project.params().value(duplicated->volumeParam) == doctest::Approx(0.5f));

    undo.undo();
    CHECK(project.findTrack(copy.id) == nullptr);

    undo.redo();
    REQUIRE(project.findTrack(copy.id) != nullptr);
    CHECK(project.findTrack(copy.id)->clips.size() == 1);
}

TEST_CASE("moving a clip to another track is undoable") {
    Project project;
    const TrackId track1 = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.startBeats = 1.0;
    undo.perform(std::make_unique<AddClipCommand>(track1, clip));
    const ClipId clipId = project.findTrack(track1)->clips.front().id;

    const TrackId track2 = project.allocId();
    undo.perform(std::make_unique<AddTrackCommand>(track2, "Track 2"));

    undo.perform(std::make_unique<MoveClipCommand>(clipId, track2, 0.0));
    CHECK(project.findTrack(track1)->clips.empty());
    REQUIRE(project.findTrack(track2)->clips.size() == 1);
    CHECK(project.findClip(track2, clipId)->startBeats == doctest::Approx(0.0));

    undo.undo();
    CHECK(project.findTrack(track2)->clips.empty());
    REQUIRE(project.findTrack(track1)->clips.size() == 1);
    CHECK(project.findClip(track1, clipId) != nullptr);
}

TEST_CASE("time signature defaults to 4/4 at the start") {
    Project project;
    REQUIRE(project.timeSignatures().size() == 1);
    const TimeSignature ts = project.timeSignatureAt(0.0);
    CHECK(ts.numerator == 4);
    CHECK(ts.denominator == 4);
    CHECK(project.timeSignatureAt(64.0).numerator == 4);
}

TEST_CASE("time signature changes are ordered and take effect until the next change") {
    Project project;
    UndoStack undo(project);

    undo.perform(std::make_unique<SetTimeSignatureCommand>(8.0, 3, 4));
    REQUIRE(project.timeSignatures().size() == 2);
    CHECK(project.timeSignatureAt(0.0).numerator == 4);
    CHECK(project.timeSignatureAt(4.0).numerator == 4);
    CHECK(project.timeSignatureAt(8.0).numerator == 3);
    CHECK(project.timeSignatureAt(20.0).numerator == 3);

    // Inserting a change ahead of an existing one keeps the map sorted.
    undo.perform(std::make_unique<SetTimeSignatureCommand>(4.0, 6, 8));
    REQUIRE(project.timeSignatures().size() == 3);
    CHECK(project.timeSignatures()[0].positionBeats == doctest::Approx(0.0));
    CHECK(project.timeSignatures()[1].positionBeats == doctest::Approx(4.0));
    CHECK(project.timeSignatures()[1].numerator == 6);
    CHECK(project.timeSignatures()[1].denominator == 8);
    CHECK(project.timeSignatures()[2].positionBeats == doctest::Approx(8.0));
}

TEST_CASE("time signature changes are undoable and redoable") {
    Project project;
    UndoStack undo(project);

    undo.perform(std::make_unique<SetTimeSignatureCommand>(8.0, 3, 4));
    REQUIRE(project.timeSignatures().size() == 2);

    undo.undo();
    REQUIRE(project.timeSignatures().size() == 1);
    CHECK(project.timeSignatureAt(8.0).numerator == 4);

    undo.redo();
    REQUIRE(project.timeSignatures().size() == 2);
    CHECK(project.timeSignatureAt(8.0).numerator == 3);
}

TEST_CASE("editing the initial time signature keeps a single beat-0 entry") {
    Project project;
    UndoStack undo(project);

    undo.perform(std::make_unique<SetTimeSignatureCommand>(0.0, 5, 4));
    REQUIRE(project.timeSignatures().size() == 1);
    CHECK(project.timeSignatureAt(0.0).numerator == 5);

    undo.undo();
    REQUIRE(project.timeSignatures().size() == 1);
    CHECK(project.timeSignatureAt(0.0).numerator == 4);
}

TEST_CASE("editing a time signature to match the previous one removes it") {
    Project project;
    UndoStack undo(project);

    undo.perform(std::make_unique<SetTimeSignatureCommand>(4.0, 3, 4));
    REQUIRE(project.timeSignatures().size() == 2); // 0:4/4, 4:3/4

    undo.perform(std::make_unique<SetTimeSignatureCommand>(4.0, 4, 4)); // matches initial
    REQUIRE(project.timeSignatures().size() == 1);
    CHECK(project.timeSignatureAt(0.0).numerator == 4);

    undo.undo();
    REQUIRE(project.timeSignatures().size() == 2);
    CHECK(project.timeSignatureAt(4.0).numerator == 3);
    CHECK(project.timeSignatureAt(4.0).denominator == 4);

    // Introducing a fresh change that already matches the previous one is a no-op.
    project.setTimeSignature(12.0, 3, 4);
    CHECK(project.timeSignatures().size() == 2);
}

TEST_CASE("resetTimeSignatures normalizes order and guarantees a beat-0 entry") {
    Project project;
    project.resetTimeSignatures({{8.0, 3, 4}, {4.0, 6, 8}});

    REQUIRE(project.timeSignatures().size() == 3);
    CHECK(project.timeSignatures()[0].positionBeats == doctest::Approx(0.0));
    CHECK(project.timeSignatures()[0].numerator == 4);
    CHECK(project.timeSignatures()[1].positionBeats == doctest::Approx(4.0));
    CHECK(project.timeSignatures()[2].positionBeats == doctest::Approx(8.0));

    project.clear();
    REQUIRE(project.timeSignatures().size() == 1);
    CHECK(project.timeSignatureAt(0.0).numerator == 4);
}

TEST_CASE("barRangeAt starts at the containing bar and spans whole bars") {
    Project project;

    BarRange range = project.barRangeAt(5.5, 4);
    CHECK(range.startBeats == doctest::Approx(4.0));
    CHECK(range.endBeats == doctest::Approx(20.0));

    range = project.barRangeAt(8.0, 4);
    CHECK(range.startBeats == doctest::Approx(8.0));
    CHECK(range.endBeats == doctest::Approx(24.0));

    range = project.barRangeAt(-1.0, 4);
    CHECK(range.startBeats == doctest::Approx(0.0));
    CHECK(range.endBeats == doctest::Approx(16.0));
}

TEST_CASE("barRangeAt follows time signature changes") {
    Project project;
    project.resetTimeSignatures({{0.0, 4, 4}, {8.0, 3, 4}});

    BarRange range = project.barRangeAt(12.5, 4);
    CHECK(range.startBeats == doctest::Approx(11.0));
    CHECK(range.endBeats == doctest::Approx(23.0));

    // The bars cross into the new signature.
    range = project.barRangeAt(4.0, 4);
    CHECK(range.startBeats == doctest::Approx(4.0));
    CHECK(range.endBeats == doctest::Approx(17.0));

    // A change partway through a bar ends that bar early.
    project.resetTimeSignatures({{0.0, 4, 4}, {10.0, 3, 4}});
    range = project.barRangeAt(9.0, 4);
    CHECK(range.startBeats == doctest::Approx(8.0));
    CHECK(range.endBeats == doctest::Approx(19.0));
}

TEST_CASE("tempo map defaults to 120 and integrates time") {
    Project project;
    REQUIRE(project.tempoChanges().size() == 1);
    CHECK(project.tempoAt(0.0) == doctest::Approx(120.0));

    // At 120 bpm one beat is 0.5s, so 8 beats = 4s and back again.
    CHECK(timeAt(project.tempoChanges(), 8.0) == doctest::Approx(4.0));
    CHECK(beatsAtTime(project.tempoChanges(), 4.0) == doctest::Approx(8.0));
}

TEST_CASE("tempo changes affect time from their point onward") {
    Project project;
    UndoStack undo(project);

    undo.perform(std::make_unique<SetTempoCommand>(4.0, 60.0)); // 60 bpm from beat 4
    REQUIRE(project.tempoChanges().size() == 2);

    // Beats 0..4 at 120 (0.5s each) = 2s; beats 4..8 at 60 (1s each) = 4s; total 6s.
    CHECK(timeAt(project.tempoChanges(), 4.0) == doctest::Approx(2.0));
    CHECK(timeAt(project.tempoChanges(), 8.0) == doctest::Approx(6.0));
    CHECK(beatsAtTime(project.tempoChanges(), 6.0) == doctest::Approx(8.0));

    CHECK(project.tempoAt(3.9) == doctest::Approx(120.0));
    CHECK(project.tempoAt(4.0) == doctest::Approx(60.0));
    CHECK(project.tempoAt(100.0) == doctest::Approx(60.0));
}

TEST_CASE("tempo changes are undoable and merge when matching the previous") {
    Project project;
    UndoStack undo(project);

    undo.perform(std::make_unique<SetTempoCommand>(0.0, 90.0));
    CHECK(project.tempoAt(0.0) == doctest::Approx(90.0));
    CHECK(project.tempoChanges().size() == 1);

    undo.undo();
    CHECK(project.tempoAt(0.0) == doctest::Approx(120.0));

    undo.redo();
    CHECK(project.tempoAt(0.0) == doctest::Approx(90.0));

    // Introducing a fresh change that matches the previous one is a no-op.
    undo.perform(std::make_unique<SetTempoCommand>(8.0, 90.0));
    CHECK(project.tempoChanges().size() == 1);
}

TEST_CASE("compound move-to-new-track undoes as a single step") {
    Project project;
    const TrackId track1 = project.tracks().front().id;

    UndoStack undo(project);
    Clip clip;
    clip.startBeats = 2.0;
    undo.perform(std::make_unique<AddClipCommand>(track1, clip));
    const ClipId clipId = project.findTrack(track1)->clips.front().id;

    const TrackId newTrack = project.allocId();
    auto compound = std::make_unique<CompoundCommand>("Move clip to new track");
    compound->add(std::make_unique<AddTrackCommand>(newTrack, "Track 2"));
    compound->add(std::make_unique<MoveClipCommand>(clipId, newTrack, 0.0));
    undo.perform(std::move(compound));

    REQUIRE(project.tracks().size() == 2);
    CHECK(project.findTrack(track1)->clips.empty());
    CHECK(project.findClip(newTrack, clipId) != nullptr);

    undo.undo();
    CHECK(project.tracks().size() == 1);
    REQUIRE(project.findTrack(track1)->clips.size() == 1);
    CHECK(project.findClip(track1, clipId)->startBeats == doctest::Approx(2.0));
}

TEST_CASE("automation evaluation interpolates and clamps") {
    std::vector<AutomationPoint> points{{0.0, 1.0f}, {4.0, 0.0f}};
    CHECK(evaluateAutomation(points, -1.0) == doctest::Approx(1.0f));
    CHECK(evaluateAutomation(points, 0.0) == doctest::Approx(1.0f));
    CHECK(evaluateAutomation(points, 2.0) == doctest::Approx(0.5f));
    CHECK(evaluateAutomation(points, 4.0) == doctest::Approx(0.0f));
    CHECK(evaluateAutomation(points, 9.0) == doctest::Approx(0.0f));
    CHECK(evaluateAutomation(std::vector<AutomationPoint>{}, 3.0, 0.25f) == doctest::Approx(0.25f));
}

TEST_CASE("normalizeAutomationPoints sorts and dedupes beats") {
    std::vector<AutomationPoint> points{{3.0, 0.3f}, {1.0, 0.1f}, {3.0, 0.9f}};
    normalizeAutomationPoints(points);
    REQUIRE(points.size() == 2);
    CHECK(points[0].beat == doctest::Approx(1.0));
    CHECK(points[1].beat == doctest::Approx(3.0));
    CHECK(points[1].value == doctest::Approx(0.9f));  // last write wins
}

TEST_CASE("automation clips add, edit and remove undoably") {
    Project project;
    UndoStack undo(project);
    const TrackId track = project.tracks().front().id;

    AutomationClip lane;
    lane.target = AutomationTarget::Param;
    lane.param = project.findTrack(track)->volumeParam;
    lane.name = "Volume";
    lane.startBeats = 2.0;
    lane.lengthBeats = 4.0;
    lane.points = {{2.0, 0.5f}, {6.0, 1.5f}};

    undo.perform(std::make_unique<AddAutomationClipCommand>(track, lane));
    REQUIRE(project.findTrack(track)->automation.size() == 1);
    const AutomationClipId laneId = project.findTrack(track)->automation.front().id;
    CHECK(project.findAutomationClip(track, laneId) != nullptr);
    CHECK(project.findTrack(track)->automation.front().points.size() == 2);

    AutomationClip edited = *project.findAutomationClip(track, laneId);
    edited.lengthBeats = 8.0;
    edited.points.push_back({10.0, 2.0f});
    undo.perform(std::make_unique<SetAutomationClipCommand>(track, edited, "Edit automation"));
    CHECK(project.findAutomationClip(track, laneId)->lengthBeats == doctest::Approx(8.0));
    CHECK(project.findAutomationClip(track, laneId)->points.size() == 3);

    undo.undo();
    CHECK(project.findAutomationClip(track, laneId)->lengthBeats == doctest::Approx(4.0));
    CHECK(project.findAutomationClip(track, laneId)->points.size() == 2);

    undo.redo();
    CHECK(project.findAutomationClip(track, laneId)->points.size() == 3);

    undo.perform(std::make_unique<RemoveAutomationClipCommand>(track, laneId));
    CHECK(project.findAutomationClip(track, laneId) == nullptr);

    undo.undo();
    CHECK(project.findAutomationClip(track, laneId) != nullptr);
    CHECK(project.findAutomationClip(track, laneId)->points.size() == 3);
}

TEST_CASE("master volume automation is added and removed undoably") {
    Project project;
    UndoStack undo(project);

    AutomationClip lane;
    lane.target = AutomationTarget::Param;
    lane.param = project.master().volumeParam;
    lane.name = "Master Volume";
    lane.startBeats = 0.0;
    lane.lengthBeats = 4.0;
    lane.points = {{0.0, 1.0f}, {4.0, 0.0f}};

    auto command = std::make_unique<AddAutomationClipCommand>(kMasterTrackId, lane);
    AddAutomationClipCommand* raw = command.get();
    undo.perform(std::move(command));
    const AutomationClipId laneId = raw->automationId();

    REQUIRE(project.master().automation.size() == 1);
    CHECK(project.findAutomation(kMasterTrackId, AutomationTarget::Param,
                                 project.master().volumeParam) != nullptr);
    CHECK(evaluateAutomation(project.master().automation, 2.0, 1.0f) == doctest::Approx(0.5f));
    for (const Track& track : project.tracks()) CHECK(track.automation.empty());

    undo.undo();
    CHECK(project.master().automation.empty());
    undo.redo();
    REQUIRE(project.findAutomationClip(kMasterTrackId, laneId) != nullptr);

    undo.perform(std::make_unique<RemoveAutomationClipCommand>(kMasterTrackId, laneId));
    CHECK(project.master().automation.empty());
}

namespace {

AutomationClip pluginLane(double start = 0.0) {
    AutomationClip lane;
    lane.name = "Synth: Cutoff";
    lane.startBeats = start;
    lane.lengthBeats = 4.0;
    lane.points = {{start, 0.25f}, {start + 4.0, 0.75f}};
    return lane;
}

PluginSlot makeSlot(Project& project, const std::string& name) {
    PluginSlot slot;
    slot.id = project.allocId();
    slot.name = name;
    return slot;
}

} // namespace

TEST_CASE("plugin parameters bind to a Param once") {
    Project project;
    const TrackId track = project.tracks().front().id;
    const PluginSlot fx = makeSlot(project, "Filter");
    REQUIRE(project.addPlugin(track, fx));

    const ParamId first = project.bindPluginParam(track, fx.id, 7, "Filter: Cutoff", 0.3f);
    REQUIRE(first != kInvalidParamId);
    CHECK(project.bindPluginParam(track, fx.id, 7, "Filter: Cutoff", 0.9f) == first);
    CHECK(project.params().value(first) == doctest::Approx(0.3f));
    CHECK(project.bindPluginParam(track, fx.id, 8, "Filter: Res", 0.0f) != first);
    CHECK(project.bindPluginParam(track, 999999, 7, "Missing", 0.0f) == kInvalidParamId);

    std::uint32_t pluginParamId = 0;
    const PluginSlot* owner =
        findPluginParamOwner(*project.findTrack(track), first, &pluginParamId);
    REQUIRE(owner != nullptr);
    CHECK(owner->id == fx.id);
    CHECK(pluginParamId == 7);
}

TEST_CASE("plugin automation is added undoably and keeps its Param across redo") {
    Project project;
    UndoStack undo(project);
    const TrackId track = project.tracks().front().id;
    const PluginSlot synth = makeSlot(project, "Synth");
    REQUIRE(project.setInstrument(track, synth));

    auto command =
        std::make_unique<AddPluginAutomationCommand>(track, synth.id, 42, pluginLane(), 0.25f);
    AddPluginAutomationCommand* raw = command.get();
    undo.perform(std::move(command));
    const AutomationClipId laneId = raw->automationId();

    const AutomationClip* lane = project.findAutomationClip(track, laneId);
    REQUIRE(lane != nullptr);
    const ParamId param = lane->param;
    CHECK(lane->target == AutomationTarget::Param);
    CHECK(param != project.findTrack(track)->volumeParam);

    undo.undo();
    CHECK(project.findAutomationClip(track, laneId) == nullptr);
    undo.redo();
    REQUIRE(project.findAutomationClip(track, laneId) != nullptr);
    CHECK(project.findAutomationClip(track, laneId)->param == param);
}

TEST_CASE("removing a plugin takes its automation with it, and undo restores both") {
    Project project;
    UndoStack undo(project);
    const TrackId track = project.tracks().front().id;
    const PluginSlot fx = makeSlot(project, "Delay");
    REQUIRE(project.addPlugin(track, fx));
    undo.perform(std::make_unique<AddPluginAutomationCommand>(track, fx.id, 3, pluginLane(), 0.5f));
    REQUIRE(project.findTrack(track)->automation.size() == 1);

    undo.perform(std::make_unique<RemovePluginCommand>(track, fx.id));
    CHECK(project.findTrack(track)->inserts.empty());
    CHECK(project.findTrack(track)->automation.empty());

    undo.undo();
    REQUIRE(project.findTrack(track)->inserts.size() == 1);
    REQUIRE(project.findTrack(track)->automation.size() == 1);
    CHECK(findPluginParamOwner(*project.findTrack(track),
                               project.findTrack(track)->automation.front().param) != nullptr);
}

TEST_CASE("replacing an instrument drops its automation until undone") {
    Project project;
    UndoStack undo(project);
    const TrackId track = project.tracks().front().id;
    const PluginSlot first = makeSlot(project, "Synth A");
    undo.perform(std::make_unique<SetInstrumentCommand>(track, first));
    undo.perform(
        std::make_unique<AddPluginAutomationCommand>(track, first.id, 1, pluginLane(), 0.5f));
    REQUIRE(project.findTrack(track)->automation.size() == 1);

    undo.perform(std::make_unique<SetInstrumentCommand>(track, makeSlot(project, "Synth B")));
    CHECK(project.findTrack(track)->automation.empty());

    undo.undo();
    CHECK(project.findTrack(track)->instrument->id == first.id);
    CHECK(project.findTrack(track)->automation.size() == 1);
}

TEST_CASE("a duplicated track's lanes point at its own Params") {
    Project project;
    const TrackId sourceId = project.tracks().front().id;
    const PluginSlot fx = makeSlot(project, "Chorus");
    REQUIRE(project.addPlugin(sourceId, fx));
    const ParamId pluginParam = project.bindPluginParam(sourceId, fx.id, 5, "Chorus: Rate", 0.4f);

    AutomationClip volumeLane = pluginLane();
    volumeLane.id = project.allocId();
    volumeLane.param = project.findTrack(sourceId)->volumeParam;
    REQUIRE(project.addAutomationClip(sourceId, volumeLane));
    AutomationClip fxLane = pluginLane();
    fxLane.id = project.allocId();
    fxLane.param = pluginParam;
    REQUIRE(project.addAutomationClip(sourceId, fxLane));

    Track copy = *project.findTrack(sourceId);
    copy.id = project.allocId();
    copy.inserts.front().id = project.allocId();
    for (AutomationClip& lane : copy.automation) lane.id = project.allocId();
    const Track* inserted = project.insertTrackAt(copy, 1, 1.0f);
    REQUIRE(inserted != nullptr);
    const Track& source = *project.findTrack(sourceId);
    const Track& dup = *project.findTrack(copy.id);

    REQUIRE(dup.automation.size() == 2);
    CHECK(dup.volumeParam != source.volumeParam);
    CHECK(dup.automation[0].param == dup.volumeParam);
    CHECK(dup.automation[1].param != pluginParam);
    std::uint32_t pluginParamId = 0;
    const PluginSlot* owner = findPluginParamOwner(dup, dup.automation[1].param, &pluginParamId);
    REQUIRE(owner != nullptr);
    CHECK(owner->id == copy.inserts.front().id);
    CHECK(pluginParamId == 5);
    CHECK(project.params().value(dup.automation[1].param) == doctest::Approx(0.4f));
    CHECK(findPluginParamOwner(source, pluginParam) != nullptr);
}

TEST_CASE("undo stack version tracks the applied state") {
    Project project;
    UndoStack undo(project);
    const ParamId volume = project.tracks().front().volumeParam;
    CHECK(undo.version() == 0);

    undo.perform(std::make_unique<SetParamCommand>(volume, 0.5f));
    const std::uint64_t afterFirst = undo.version();
    CHECK(afterFirst != 0);
    undo.undo();
    CHECK(undo.version() == 0);
    undo.redo();
    CHECK(undo.version() == afterFirst);

    undo.perform(std::make_unique<SetParamCommand>(volume, 0.7f));
    CHECK(undo.version() != afterFirst);
    undo.undo();
    CHECK(undo.version() == afterFirst);
}

TEST_CASE("tracks get a pan param that duplicates carry over") {
    Project project;
    const TrackId sourceId = project.tracks().front().id;
    const ParamId pan = project.findTrack(sourceId)->panParam;
    REQUIRE(pan != kInvalidParamId);
    CHECK(project.params().find(pan)->range.min == doctest::Approx(-1.0f));
    CHECK(project.master().panParam != kInvalidParamId);
    project.params().setValue(pan, -0.5f);

    AutomationClip lane;
    lane.id = project.allocId();
    lane.param = pan;
    lane.points = {{0.0, -1.0f}, {4.0, 1.0f}};
    REQUIRE(project.addAutomationClip(sourceId, lane));

    Track copy = *project.findTrack(sourceId);
    copy.id = project.allocId();
    copy.automation.front().id = project.allocId();
    project.insertTrackAt(copy, 1, 1.0f);
    const Track& dup = *project.findTrack(copy.id);
    CHECK(dup.panParam != pan);
    CHECK(project.params().value(dup.panParam) == doctest::Approx(-0.5f));
    CHECK(dup.automation.front().param == dup.panParam);
}

TEST_CASE("plugins are told the bar and time signature in effect") {
    Project project;
    Engine engine(project);
    RenderPlan plan;
    plan.timeSignatures = {{0.0, 4, 4}, {8.0, 3, 4}};

    ProcessContext ctx;
    ctx.positionBeats = 5.0;
    engine.fillMusicalTime(ctx, &plan);
    CHECK(ctx.timeSigNumerator == 4);
    CHECK(ctx.barStartBeats == doctest::Approx(4.0));
    CHECK(ctx.barNumber == 1);

    ctx.positionBeats = 12.5;
    engine.fillMusicalTime(ctx, &plan);
    CHECK(ctx.timeSigNumerator == 3);
    CHECK(ctx.timeSigDenominator == 4);
    CHECK(ctx.barStartBeats == doctest::Approx(11.0));
    CHECK(ctx.barNumber == 3);
}

TEST_CASE("saving over a project folder drops deleted tracks") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "mxr_test_resave";
    std::error_code ec;
    fs::remove_all(dir, ec);

    Project project;
    Engine engine(project);
    project.addTrack("Track 2");
    const TrackId third = project.addTrack("Track 3");
    project.params().setValue(project.tracks().front().panParam, 0.25f);
    REQUIRE(saveProject(project, engine, dir.string()));
    CHECK(fs::exists(dir / "track3"));

    REQUIRE(project.removeTrack(third));
    REQUIRE(saveProject(project, engine, dir.string()));
    CHECK_FALSE(fs::exists(dir / "track3"));

    Project loaded;
    Engine loadedEngine(loaded);
    REQUIRE(loadProject(loaded, loadedEngine, dir.string()));
    CHECK(loaded.tracks().size() == 2);
    CHECK(loaded.params().value(loaded.tracks().front().panParam) == doctest::Approx(0.25f));

    fs::remove_all(dir, ec);
}

TEST_CASE("read-ahead covers each track's whole path to the output") {
    // Track 0 (100 samples of plugins) -> master; track 1 (no plugins) -> bus
    // track 2 (50) -> master; master inserts add 20. Order is upstream-first.
    const std::vector<int> chain = {100, 0, 50};
    const std::vector<int> dest = {-1, 2, -1};
    const std::vector<std::size_t> order = {0, 1, 2};
    const LatencyPaths paths = computeLatencyPaths(chain, dest, order, 20);

    CHECK(paths.downstream[0] == 20);
    CHECK(paths.readAhead[0] == 120);
    CHECK(paths.downstream[2] == 20);
    CHECK(paths.readAhead[2] == 70);
    // Everything feeding the bus lines up with the bus's own sources.
    CHECK(paths.downstream[1] == 70);
    CHECK(paths.readAhead[1] == 70);
    CHECK(paths.maxReadAhead == 120);

    const LatencyPaths none = computeLatencyPaths({0, 0}, {-1, -1}, {0, 1}, 0);
    CHECK(none.maxReadAhead == 0);
    CHECK(none.readAhead[1] == 0);
}

TEST_CASE("asset library keeps only the listed assets") {
    AssetLibrary library;
    const std::string a = library.createTone(0.01, 440.0, 48000.0);
    const std::string b = library.createTone(0.01, 220.0, 48000.0);
    REQUIRE(library.size() == 2);

    const std::shared_ptr<const AudioClipData> held = library.get(b);
    library.retainOnly({a});
    CHECK(library.size() == 1);
    CHECK(library.get(a) != nullptr);
    CHECK(library.get(b) == nullptr);
    // A buffer still referenced elsewhere (e.g. by a render plan) stays valid.
    REQUIRE(held != nullptr);
    CHECK_FALSE(held->samples.empty());
}
