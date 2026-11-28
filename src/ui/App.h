#pragma once

#include <cstdint>

#include <RmlUi/Core.h>

#include "core/Param.h"
#include "core/Project.h"
#include "core/UndoStack.h"

namespace mxr {

class Engine;

struct UiModel {
    Rml::String play_label = "Play";
    Rml::String position_text = "0.00";
    Rml::String file_path;
    int sample_rate = 48000;
    float tempo = 120.0f;
    int undo_depth = 0;
    int redo_depth = 0;
};

class App : public Rml::EventListener {
public:
    App(Project& project, Engine& engine);
    ~App() override;

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    int run();

    void ProcessEvent(Rml::Event& event) override;

private:
    enum class DragMode { None, Seek, Clip };

    bool init();
    void shutdown();
    void frame();
    void syncModel();

    void buildRulerTicks();
    void rebuildTimeline();
    void updatePlayhead();

    void beginSeek(float mouse_x);
    void beginClipDrag(Rml::Element* element, float mouse_x);
    void updateDrag(float mouse_x);
    void endDrag();

    void addAudioClip(const std::string& source, const std::string& name, double length_beats);
    void removeSelectedClip();

    static bool parseClipId(const Rml::String& element_id, TrackId& track_id, ClipId& clip_id);
    static Rml::String makeClipId(TrackId track_id, ClipId clip_id);

    Project& project_;
    Engine& engine_;
    UndoStack undo_;

    UiModel model_;
    ParamId toneGainId_ = kInvalidParamId;

    Rml::Context* context_ = nullptr;
    Rml::ElementDocument* document_ = nullptr;
    Rml::Element* ruler_ = nullptr;
    Rml::Element* playhead_ = nullptr;
    Rml::Element* lanes_ = nullptr;
    Rml::DataModelHandle model_handle_;

    bool backendReady_ = false;
    bool rmlReady_ = false;
    bool lastPlaying_ = false;
    float lastPlayheadLeft_ = -1.0f;

    double pixelsPerBeat_ = 40.0;
    double timelineBeats_ = 32.0;

    std::uint64_t lastRevision_ = 0;
    TrackId selectedTrack_ = 0;
    ClipId selectedClip_ = 0;

    DragMode dragMode_ = DragMode::None;
    TrackId dragTrack_ = 0;
    ClipId dragClip_ = 0;
    Rml::Element* dragElement_ = nullptr;
    Rml::Element* dragLane_ = nullptr;
    double dragGrabBeats_ = 0.0;
    double dragOriginalStart_ = 0.0;
    double dragPendingStart_ = 0.0;
};

} // namespace mxr
