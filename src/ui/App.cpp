#include "ui/App.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#include <RmlUi/Core.h>

#include "RmlUi_Backend.h"
#include "core/commands/AddClipCommand.h"
#include "core/commands/MoveClipCommand.h"
#include "core/commands/RemoveClipCommand.h"
#include "engine/Engine.h"

namespace mxr {
namespace {

constexpr const char* kAssetDir = MXR_ASSET_DIR;
constexpr const char* kFontDir = MXR_FONT_DIR;
constexpr double kPixelsPerBeat = 40.0;
constexpr double kTimelineBeats = 32.0;
constexpr double kSnapBeats = 0.25;

Rml::String formatBeats(double beats) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", beats);
    return buffer;
}

double snap(double beats) {
    return std::round(beats / kSnapBeats) * kSnapBeats;
}

} // namespace

App::App(Project& project, Engine& engine)
    : project_(project), engine_(engine), undo_(project) {}

App::~App() { shutdown(); }

bool App::init() {
    if (!Backend::Initialize("mxr", 1280, 720, true)) return false;
    backendReady_ = true;

    Rml::SetSystemInterface(Backend::GetSystemInterface());
    Rml::SetRenderInterface(Backend::GetRenderInterface());
    if (!Rml::Initialise()) return false;
    rmlReady_ = true;

    Rml::LoadFontFace(std::string(kFontDir) + "/LatoLatin-Regular.ttf");
    Rml::LoadFontFace(std::string(kFontDir) + "/LatoLatin-Bold.ttf");

    context_ = Rml::CreateContext("main", Rml::Vector2i(1280, 720));
    if (!context_) return false;

    model_.sample_rate = static_cast<int>(engine_.sampleRate());
    model_.tempo = static_cast<float>(project_.transport().tempo.load());
    model_.position_text = formatBeats(project_.transport().positionBeats.load());

    Rml::DataModelConstructor constructor = context_->CreateDataModel("ui");
    if (!constructor) return false;

    constructor.Bind("play_label", &model_.play_label);
    constructor.Bind("position_text", &model_.position_text);
    constructor.Bind("file_path", &model_.file_path);
    constructor.Bind("sample_rate", &model_.sample_rate);
    constructor.Bind("tempo", &model_.tempo);
    constructor.Bind("undo_depth", &model_.undo_depth);
    constructor.Bind("redo_depth", &model_.redo_depth);

    constructor.BindEventCallback(
        "toggle_play", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            Transport& t = project_.transport();
            t.playing.store(!t.playing.load());
        });
    constructor.BindEventCallback(
        "load_file", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            const std::string path = model_.file_path;
            if (!engine_.loadFileAsset(path)) return;
            const double seconds = engine_.assetDurationSeconds(path);
            const double tempo = project_.transport().tempo.load();
            const double lengthBeats = std::max(1.0, seconds * tempo / 60.0);
            std::string name = path;
            const size_t slash = path.find_last_of("/\\");
            if (slash != std::string::npos) name = path.substr(slash + 1);
            addAudioClip(path, name, lengthBeats);
        });
    constructor.BindEventCallback(
        "add_tone", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            const std::string key = engine_.createToneAsset(2.0, 440.0);
            const double tempo = project_.transport().tempo.load();
            addAudioClip(key, "Tone", 2.0 * tempo / 60.0);
        });
    constructor.BindEventCallback(
        "remove_clip", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            removeSelectedClip();
        });
    constructor.BindEventCallback(
        "undo", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { undo_.undo(); });
    constructor.BindEventCallback(
        "redo", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { undo_.redo(); });

    model_handle_ = constructor.GetModelHandle();

    document_ = context_->LoadDocument(std::string(kAssetDir) + "/main.rml");
    if (!document_) return false;

    ruler_ = document_->GetElementById("ruler");
    playhead_ = document_->GetElementById("playhead");
    lanes_ = document_->GetElementById("lanes");
    if (!ruler_ || !playhead_ || !lanes_) return false;

    ruler_->AddEventListener("mousedown", this);
    document_->AddEventListener("mousemove", this);
    document_->AddEventListener("mouseup", this);

    buildRulerTicks();
    rebuildTimeline();

    document_->Show();

    lastPlaying_ = project_.transport().playing.load();
    return true;
}

void App::shutdown() {
    context_ = nullptr;
    document_ = nullptr;
    ruler_ = playhead_ = lanes_ = nullptr;
    dragElement_ = dragLane_ = nullptr;
    if (rmlReady_) {
        Rml::Shutdown();
        rmlReady_ = false;
    }
    if (backendReady_) {
        Backend::Shutdown();
        backendReady_ = false;
    }
}

int App::run() {
    if (!init()) return 1;
    while (Backend::ProcessEvents(context_)) {
        frame();
    }
    return 0;
}

void App::frame() {
    syncModel();
    if (project_.revision() != lastRevision_) {
        engine_.rebuildPlan(project_);
        rebuildTimeline();
    }
    updatePlayhead();
    context_->Update();
    Backend::BeginFrame();
    context_->Render();
    Backend::PresentFrame();
}

void App::syncModel() {
    Transport& t = project_.transport();

    const bool playing = t.playing.load();
    if (playing != lastPlaying_) {
        lastPlaying_ = playing;
        model_.play_label = playing ? "Pause" : "Play";
        model_handle_.DirtyVariable("play_label");
    }

    model_.position_text = formatBeats(t.positionBeats.load());
    model_handle_.DirtyVariable("position_text");

    if (model_.tempo != static_cast<float>(t.tempo.load())) {
        t.tempo.store(static_cast<double>(model_.tempo));
    }

    const int undoDepth = static_cast<int>(undo_.undoDepth());
    if (undoDepth != model_.undo_depth) {
        model_.undo_depth = undoDepth;
        model_handle_.DirtyVariable("undo_depth");
    }

    const int redoDepth = static_cast<int>(undo_.redoDepth());
    if (redoDepth != model_.redo_depth) {
        model_.redo_depth = redoDepth;
        model_handle_.DirtyVariable("redo_depth");
    }
}

void App::buildRulerTicks() {
    ruler_->SetInnerRML("");

    const int bars = static_cast<int>(kTimelineBeats / 4.0);
    for (int bar = 0; bar <= bars; ++bar) {
        const double beat = bar * 4.0;

        Rml::ElementPtr tick = document_->CreateElement("div");
        tick->SetClass("tick", true);
        tick->SetClass("bar", true);
        tick->SetProperty("left", std::to_string(static_cast<int>(beat * kPixelsPerBeat)) + "px");

        Rml::ElementPtr label = document_->CreateElement("div");
        label->SetClass("tick-label", true);
        label->SetInnerRML(std::to_string(bar + 1));
        tick->AppendChild(std::move(label));

        ruler_->AppendChild(std::move(tick));
    }

    for (int beat = 0; beat <= static_cast<int>(kTimelineBeats); ++beat) {
        if (beat % 4 == 0) continue;
        Rml::ElementPtr tick = document_->CreateElement("div");
        tick->SetClass("tick", true);
        tick->SetProperty("left", std::to_string(static_cast<int>(beat * kPixelsPerBeat)) + "px");
        ruler_->AppendChild(std::move(tick));
    }
}

void App::rebuildTimeline() {
    lanes_->SetInnerRML("");
    dragElement_ = nullptr;
    dragLane_ = nullptr;

    for (const Track& track : project_.tracks()) {
        Rml::ElementPtr lane = document_->CreateElement("div");
        lane->SetClass("lane", true);
        Rml::Element* laneRaw = lane.get();

        for (const Clip& clip : track.clips) {
            Rml::ElementPtr element = document_->CreateElement("div");
            element->SetClass("clip", true);
            if (track.id == selectedTrack_ && clip.id == selectedClip_) {
                element->SetClass("selected", true);
            }
            element->SetId(makeClipId(track.id, clip.id));
            element->SetProperty("left", std::to_string(static_cast<int>(clip.startBeats * kPixelsPerBeat)) + "px");
            element->SetProperty("width", std::to_string(static_cast<int>(clip.lengthBeats * kPixelsPerBeat)) + "px");
            element->SetInnerRML(clip.name);
            element->AddEventListener("mousedown", this);
            laneRaw->AppendChild(std::move(element));
        }

        lanes_->AppendChild(std::move(lane));
    }

    lastRevision_ = project_.revision();
}

void App::updatePlayhead() {
    const double position = project_.transport().positionBeats.load();
    const float left = static_cast<float>(position * kPixelsPerBeat);
    if (left != lastPlayheadLeft_) {
        lastPlayheadLeft_ = left;
        playhead_->SetProperty("left", std::to_string(static_cast<int>(left)) + "px");
    }
}

void App::beginSeek(float mouse_x) {
    const double left = ruler_->GetAbsoluteLeft();
    const double beat = std::clamp((mouse_x - left) / kPixelsPerBeat, 0.0, kTimelineBeats);
    project_.transport().positionBeats.store(beat);
    dragMode_ = DragMode::Seek;
    lastPlayheadLeft_ = -1.0f;
}

void App::beginClipDrag(Rml::Element* element, float mouse_x) {
    TrackId trackId = 0;
    ClipId clipId = 0;
    if (!parseClipId(element->GetId(), trackId, clipId)) return;

    const Clip* clip = project_.findClip(trackId, clipId);
    if (!clip) return;

    if (Rml::Element* previous = document_->GetElementById(makeClipId(selectedTrack_, selectedClip_))) {
        previous->SetClass("selected", false);
    }
    element->SetClass("selected", true);

    selectedTrack_ = trackId;
    selectedClip_ = clipId;

    dragMode_ = DragMode::Clip;
    dragTrack_ = trackId;
    dragClip_ = clipId;
    dragElement_ = element;
    dragLane_ = element->GetParentNode();
    dragOriginalStart_ = clip->startBeats;
    dragPendingStart_ = clip->startBeats;
    dragGrabBeats_ = (mouse_x - element->GetAbsoluteLeft()) / kPixelsPerBeat;
}

void App::updateDrag(float mouse_x) {
    if (dragMode_ == DragMode::Seek) {
        const double left = ruler_->GetAbsoluteLeft();
        const double beat = std::clamp((mouse_x - left) / kPixelsPerBeat, 0.0, kTimelineBeats);
        project_.transport().positionBeats.store(beat);
        lastPlayheadLeft_ = -1.0f;
    } else if (dragMode_ == DragMode::Clip && dragLane_ && dragElement_) {
        const double laneLeft = dragLane_->GetAbsoluteLeft();
        double beat = (mouse_x - laneLeft) / kPixelsPerBeat - dragGrabBeats_;
        beat = std::clamp(snap(beat), 0.0, kTimelineBeats);
        dragPendingStart_ = beat;
        dragElement_->SetProperty("left", std::to_string(static_cast<int>(beat * kPixelsPerBeat)) + "px");
    }
}

void App::endDrag() {
    if (dragMode_ == DragMode::Clip && dragPendingStart_ != dragOriginalStart_) {
        undo_.perform(std::make_unique<MoveClipCommand>(dragTrack_, dragClip_, dragPendingStart_));
    }
    dragMode_ = DragMode::None;
    dragElement_ = nullptr;
    dragLane_ = nullptr;
}

void App::addAudioClip(const std::string& source, const std::string& name, double lengthBeats) {
    if (project_.tracks().empty()) return;

    TrackId trackId = selectedTrack_;
    if (!project_.findTrack(trackId)) {
        trackId = project_.tracks().front().id;
    }

    Clip clip;
    clip.name = name;
    clip.source = source;
    clip.startBeats = std::clamp(snap(project_.transport().positionBeats.load()), 0.0, kTimelineBeats);
    clip.lengthBeats = lengthBeats;

    auto command = std::make_unique<AddClipCommand>(trackId, clip, "Add clip");
    AddClipCommand* raw = command.get();
    undo_.perform(std::move(command));

    selectedTrack_ = trackId;
    selectedClip_ = raw->clipId();
}

void App::removeSelectedClip() {
    if (selectedClip_ == 0) return;
    undo_.perform(std::make_unique<RemoveClipCommand>(selectedTrack_, selectedClip_, "Remove clip"));
    selectedClip_ = 0;
}

bool App::parseClipId(const Rml::String& element_id, TrackId& track_id, ClipId& clip_id) {
    if (element_id.rfind("clip:", 0) != 0) return false;
    const size_t separator = element_id.find(':', 5);
    if (separator == Rml::String::npos) return false;
    try {
        track_id = std::stoull(element_id.substr(5, separator - 5));
        clip_id = std::stoull(element_id.substr(separator + 1));
    } catch (...) {
        return false;
    }
    return true;
}

Rml::String App::makeClipId(TrackId track_id, ClipId clip_id) {
    return "clip:" + std::to_string(track_id) + ":" + std::to_string(clip_id);
}

void App::ProcessEvent(Rml::Event& event) {
    const Rml::String& type = event.GetType();

    if (type == "mousedown") {
        Rml::Element* element = event.GetCurrentElement();
        if (!element) return;
        const Rml::String& id = element->GetId();
        const float mouse_x = event.GetParameter<float>("mouse_x", 0.0f);
        if (id == "ruler") {
            beginSeek(mouse_x);
            event.StopPropagation();
        } else if (id.rfind("clip:", 0) == 0) {
            beginClipDrag(element, mouse_x);
            event.StopPropagation();
        }
    } else if (type == "mousemove") {
        if (dragMode_ != DragMode::None) {
            updateDrag(event.GetParameter<float>("mouse_x", 0.0f));
        }
    } else if (type == "mouseup") {
        if (dragMode_ != DragMode::None) {
            endDrag();
        }
    }
}

} // namespace mxr
