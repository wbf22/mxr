#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>

#include "core/Param.h"
#include "core/Project.h"
#include "core/UndoStack.h"
#include "engine/AudioInput.h"
#include "engine/MidiInput.h"
#include "engine/PluginHost.h"

struct GLFWwindow;

namespace mxr {

class Engine;
class ExportSession;
struct AudioClipData;

struct UiModel {
    Rml::String play_label = "Play";
    Rml::String position_text = "0:00";
    int sample_rate = 48000;
    int undo_depth = 0;
    int redo_depth = 0;
    Rml::String plugin_status = "Plugins: -";
    Rml::String plugin_filter;
    Rml::String auto_filter;
};

struct FaderRef {
    TrackId track = 0;
    Rml::Element* fill = nullptr;
    Rml::Element* panFill = nullptr;
};

class App : public Rml::EventListener {
public:
    App(Project& project, Engine& engine);
    ~App() override;

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    int run();

    void ProcessEvent(Rml::Event& event) override;

    static bool keyDownCallback(Rml::Context* context, Rml::Input::KeyIdentifier key,
                                int key_modifier, float dp_ratio, bool priority);
    // Wraps the backend's GLFW key callback so the on-screen keyboard can read
    // raw keys (the backend maps no punctuation keys to RmlUi identifiers).
    static void glfwKeyCallback(GLFWwindow* window, int key, int scancode, int action, int mods);
    static void glfwCloseCallback(GLFWwindow* window);

private:
    enum class DragMode {
        None,
        Seek,
        Clip,
        ClipResizeLeft,
        ClipResizeRight,
        Fader,
        MidiMove,
        MidiResizeLeft,
        MidiResizeRight,
        AutoResizeLeft,
        AutoResizeRight,
        AutoMove,
        AutoPoint,
        SelectBox,
        TimelineSelect,
        TimelineScroll,
        WindowMove,
        Loop,
        EditorSeek,
        NoteVelocity
    };
    enum class SlotMode { None, Source, Plugins };

    struct DragClipRef {
        TrackId track = 0;
        ClipId clip = 0;
        double originalStart = 0.0;
        Rml::Element* element = nullptr;
    };
    struct DragAutoRef {
        TrackId track = 0;
        AutomationClipId clip = 0;
        double originalStart = 0.0;
        Rml::Element* element = nullptr;
    };

    bool init();
    void shutdown();
    void frame();
    void present();
    void syncModel();
    void syncTrackHeaders();
    void refreshMidiDevices();
    void refreshAudioDevices();

    void buildRulerTicks();
    // Absolute-beat bar boundaries in [fromBeat, toBeat], with the same 0-based
    // numbering the timeline ruler uses. Shared by the timeline and editors.
    std::vector<std::pair<double, int>> collectBarMarks(double fromBeat, double toBeat) const;
    void rebuildTimeline();
    Rml::ElementPtr buildTrackHeader(const Track& track, bool is_master);
    bool isEditingTrackName() const;
    void updatePlayhead();

    void applyTimelineScroll();
    void scrollTimelineBy(double delta);
    void zoomTimeline(double factor, double anchor_client_x);
    void zoomPianoRoll(double factor, double anchor_client_x);
    void zoomAutomationEditor(double factor, double anchor_client_x);
    void applyPinchZoom();
    void refreshTimelineWidth();
    void updateTimelineExtent();
    void updateTimelineScrollbar();
    void followPlayhead();
    double maxTimelineScroll() const;
    void beginTimelineScrollDrag(float mouse_x);
    void updateTimelineScrollDrag(float mouse_x);

    void applyTimeSignatureFromUi();
    void syncTimeSignatureControls();

    double beatToX(double beats) const;
    double xToBeat(double x) const;
    // Snap grid (beats) for the current zoom and tempo at `beats`.
    double gridBeatsAt(double beats) const;
    double snap(double beats) const;
    void applyTempoFromUi();
    void syncTempoControl();

    void beginSeek(float mouse_x, bool snap);
    void beginLoopDrag(float mouse_x, bool snap);
    void updateLoopDrag(float mouse_x);
    void endLoopDrag();
    void updateLoopRegion();
    void clearLoop();
    void beginClipDrag(Rml::Element* element, float mouse_x, bool additive = false);
    void buildDragGroup(double draggedStart);
    void commitDragGroup(double delta);
    void beginWindowDrag(Rml::Element* header, float mouse_x, float mouse_y);
    void updateWindowDrag(float mouse_x, float mouse_y);
    void endWindowDrag();
    void beginClipResize(Rml::Element* element, float mouse_x, int edge);
    void updateClipResize(float mouse_x, bool snapToGrid);
    void endClipResize();
    void beginFaderDrag(Rml::Element* element, float mouse_x);
    void setPanFill(Rml::Element* fill, float pan);
    // The value an automation lane on `param` drives at `beat`, if one covers it
    // (mirrors the engine: the last covering lane wins).
    bool automatedValue(const Track& track, ParamId param, double beat, float& value) const;
    void updateDrag(float mouse_x, float mouse_y, bool snapToGrid);
    void updateFader(float mouse_x);
    void endDrag();

    void addTrack();
    void duplicateTrack(TrackId track_id);
    void removeTrack(TrackId track_id);
    void addAudioClip(const std::string& source, const std::string& name, double length_beats);
    void addMidiClip();
    void removeSelection();

    void scanPlugins();
    void openSlotWindow(TrackId track_id, SlotMode mode, std::uint64_t focus_slot = 0);
    void closeSlotWindow();
    void buildSlotWindow();
    void buildBrowserList();
    void addPluginToTrack(TrackId track_id, std::size_t plugin_index);
    void removePlugin(TrackId track_id, std::uint64_t slot_id);
    void removeInstrument(TrackId track_id);
    void movePlugin(TrackId track_id, std::uint64_t slot_id, int delta);
    void selectTrack(TrackId track_id);

    void toggleTrackFlag(TrackId track_id, bool solo);
    void toggleRecord(TrackId track_id);
    void startRecording(TrackId track_id);
    void ensureRecordingPreview();
    void ensureRecordingAutomationRow();
    void stopRecording();
    void beginRecordingCapture();
    // True if an instrument take captured notes/pitch before the downbeat.
    bool recordingPlayedDuringCountIn() const;
    std::vector<std::pair<int, TrackId>> audioRecordPlan() const;
    void pollMidiInput();
    void recordMidiEvent(const MidiEvent& event);
    void updateRecordingPreview();
    Rml::Element* laneForTrack(TrackId track_id);

    void buildKeyboard();
    void appendKeyLabel(Rml::Element* key, int pitch);
    void keyboardNoteOn(int pitch);
    void keyboardNoteOff(int pitch);
    void releaseKeyboardNotes();
    void dragKeyboardTo(Rml::Element* target);
    void releaseKeyboardDrag();
    // Returns true when the key was consumed as a note (or Esc) and must not
    // reach RmlUi.
    bool handleQwertyKey(int glfw_key, int action, int mods);
    void setQwertyCapture(bool on);
    void shiftQwertyOctave(int delta);
    void updateKeyboardStatus();
    bool qwertyHolds(int pitch) const;
    void toggleKeyboard();
    void buildMixWindow();
    void toggleMix();
    void closeMix();
    void buildAudioRouteWindow();
    void toggleAudioRoute();
    void closeAudioRoute();
    void buildClipContent(Rml::Element* content, const Clip& clip);
    void appendWaveform(Rml::Element* clip_element, const Clip& clip);
    const std::vector<float>& peaksForSource(const std::string& source);
    std::vector<float> computeWaveformPeaks(const AudioClipData& data, std::size_t max_bars);
    Rml::Element* appendRecordingNote(int pitch, double start_beat, double length_beats);

    void openAutomationPicker(TrackId track_id);
    void closeAutomationPicker();
    void buildAutomationPicker();
    AutomationClip newAutomationClip(float initial) const;
    void addPluginAutomation(TrackId track_id, std::uint64_t slot_id, std::uint32_t param_id);
    void addAutomationForTarget(TrackId track_id, AutomationTarget target,
                                ParamId param = kInvalidParamId);
    void openAutomationEditor(TrackId track_id, AutomationClipId clip_id);
    void closeAutomationEditor();
    void buildAutomationEditor();
    void handleAutomationGridDoubleClick(float mouse_x, float mouse_y);
    void handleAutomationPointClick(const Rml::String& element_id);
    void beginAutomationPointDrag(const Rml::String& element_id, float mouse_x, float mouse_y);
    void updateAutomationPointDrag(float mouse_x, float mouse_y);
    void endAutomationPointDrag();
    void beginAutomationResize(Rml::Element* element, float mouse_x, int edge);
    void updateAutomationResize(float mouse_x, bool snapToGrid);
    void endAutomationResize();
    void beginAutomationMove(Rml::Element* element, float mouse_x);
    void updateAutomationMove(float mouse_x, bool snapToGrid);
    void endAutomationMove();
    void selectAutomation(TrackId track_id, AutomationClipId clip_id, bool additive = false);
    void renderAutomationCurve(Rml::Element* container, const AutomationClip& clip,
                               double height, float min_value, float max_value);
    void autoTargetRange(const AutomationClip& clip, float& min_value, float& max_value) const;
    // Human-readable value for a lane: the plugin's own text for plugin
    // parameters, dB for volume, L/C/R for pan.
    std::string automationValueText(TrackId track_id, const AutomationClip& clip,
                                    float value) const;
    Rml::ElementPtr buildAutomationRow(const Track& track);
    // One row per automation target, appended under the lane's clip area.
    void appendAutomationRows(Rml::Element* lane, const Track& track);
    // The master bus followed by every project track, for code that handles
    // automation strips on any timeline row.
    std::vector<const Track*> timelineTracks() const;
    void appendAutomationStrip(Rml::Element* row, const Track& track, const AutomationClip& clip);

    void openExportDialog();
    void closeExportDialog();
    void browseExportPath();
    void runExport();
    void stepExportFrame();
    std::string defaultExportPath() const;

    void openPianoRoll(TrackId track_id, ClipId clip_id);
    void closePianoRoll();
    void buildPianoRoll();
    void layoutPianoRoll();
    // Playhead lines in the piano roll / automation editors, driven by and
    // seeking the shared transport position.
    void updateEditorPlayheads();
    void beginEditorSeek(float mouse_x, bool automation);
    void updateEditorSeek(float mouse_x);
    void handleGridDoubleClick(Rml::Element* target, float mouse_x, float mouse_y);
    void beginNoteDrag(const Rml::String& element_id, float mouse_x, float mouse_y, int edge);
    int noteEdgeAt(const MidiNote& note, float mouse_x) const;
    int noteEdgeModeForSpan(double startBeats, double lengthBeats, float mouse_x) const;
    int noteEdgeModeForId(const Rml::String& element_id, float mouse_x) const;
    void updateNoteDrag(float mouse_x, float mouse_y, bool snapToGrid);
    void endNoteDrag();
    void updateNoteElement(std::uint64_t note_id, const MidiNote& note);
    void beginBoxSelect(float mouse_x, float mouse_y);
    void updateBoxSelect(float mouse_x, float mouse_y);
    void endBoxSelect();
    void beginTimelineSelect(float mouse_x, float mouse_y);
    void updateTimelineSelect(float mouse_x, float mouse_y);
    void endTimelineSelect();
    bool isClipSelected(TrackId track_id, ClipId clip_id) const;
    bool isAutomationSelected(AutomationClipId clip_id) const;
    std::set<ClipId> currentClipSelection() const;
    std::set<AutomationClipId> currentAutomationSelection() const;
    void refreshClipSelection();
    void duplicateSelection();
    void duplicateSelectedNotes();
    void refreshNoteSelection();
    void quantizeNotes();
    void deleteSelectedNotes();
    void deleteNotes(const std::set<std::uint64_t>& notes);
    void showNoteContextMenu(float x, float y);
    void beginNoteVelocityDrag(float mouse_x);
    void updateNoteVelocityDrag(float mouse_x);
    void endNoteVelocityDrag();
    void copySelection();
    void pasteClipboard();
    // Returns false if the save was cancelled or failed.
    bool saveProjectToChosen();
    void openProjectFromPicker();

    // Unsaved-changes guard for quitting and opening another project.
    enum class PendingAction { None, Quit, Open };
    // Plugin edits made in a plugin's own window don't go through the undo
    // stack, so they are tracked by the global touch counter instead.
    bool isDirty() const {
        return recoveredUnsaved_ || undo_.version() != savedVersion_ ||
               pluginParamTouchCounter().load(std::memory_order_relaxed) != savedTouchSerial_;
    }
    void markSaved() {
        recoveredUnsaved_ = false;
        savedVersion_ = undo_.version();
        savedTouchSerial_ = pluginParamTouchCounter().load(std::memory_order_relaxed);
    }
    void promptUnsaved(PendingAction action);
    void resolveUnsaved(bool save, bool proceed);
    void runPendingAction(PendingAction action);
    void updateWindowTitle();

    // Autosave / crash recovery. The recovery folder only exists while there
    // is unsaved work, so finding one at startup means the last session ended
    // without a clean exit.
    static std::string recoveryDirectory();
    void autosaveTick();
    void clearRecovery();
    void offerRecovery();
    void resolveRecovery(bool restore);
    bool loadProjectFrom(const std::string& directory);
    void showToast(const Rml::String& message);
    void applyGridDivision(const Rml::String& label);
    static double gridBeatsForLabel(const Rml::String& label);
    void showContextMenu(float x, float y,
                         const std::vector<std::pair<Rml::String, Rml::String>>& items);
    void showColorMenu(float x, float y, TrackId track_id);
    void hideContextMenu();

    static bool parseClipId(const Rml::String& element_id, TrackId& track_id, ClipId& clip_id);
    static bool parseFaderId(const Rml::String& element_id, TrackId& track_id);
    static bool parseInsertId(const Rml::String& element_id, TrackId& track_id,
                              std::uint64_t& slot_id);
    static bool parseChainId(const Rml::String& element_id, TrackId& track_id,
                             std::uint64_t& slot_id);
    static Rml::String makeClipId(TrackId track_id, ClipId clip_id);
    static Rml::String makeFaderId(TrackId track_id);
    static Rml::String makeTrackId(TrackId track_id);
    static Rml::String makeInsertId(TrackId track_id, std::uint64_t slot_id);
    const PluginSlot* findTrackPlugin(TrackId track_id, std::uint64_t slot_id) const;
    static Rml::String makeAutomationId(TrackId track_id, AutomationClipId clip_id);
    static bool parseAutomationId(const Rml::String& element_id, TrackId& track_id,
                                  AutomationClipId& clip_id);

    static App* instance_;

    Project& project_;
    Engine& engine_;
    UndoStack undo_;
    std::vector<std::unique_ptr<PluginHost>> pluginHosts_;

    UiModel model_;

    Rml::Context* context_ = nullptr;
    Rml::ElementDocument* document_ = nullptr;
    Rml::Element* timeline_ = nullptr;
    Rml::Element* ruler_ = nullptr;
    Rml::Element* rulerTicks_ = nullptr;
    Rml::Element* rulerClip_ = nullptr;
    Rml::Element* playhead_ = nullptr;
    Rml::Element* playheadClip_ = nullptr;
    Rml::Element* rows_ = nullptr;
    Rml::Element* metronomeBtn_ = nullptr;
    Rml::Element* timelineHScroll_ = nullptr;
    Rml::Element* timelineThumb_ = nullptr;
    Rml::Element* pianoRoll_ = nullptr;
    Rml::Element* prHeader_ = nullptr;
    Rml::Element* prKeys_ = nullptr;
    Rml::Element* prGrid_ = nullptr;
    Rml::Element* prScroll_ = nullptr;
    Rml::Element* prRuler_ = nullptr;
    Rml::Element* prRulerContent_ = nullptr;
    Rml::Element* prPlayhead_ = nullptr;
    bool prPlayheadVisible_ = false;
    float lastPrPlayheadLeft_ = -1.0f;
    Rml::Element* prGridSelect_ = nullptr;
    bool prCenterPending_ = false;
    int prCenterPitch_ = 60;
    double prTotalBeats_ = 16.0;
    double prGridBeats_ = 0.25;
    Rml::String prGridLabel_ = "1/16";

    // Piano-roll elements that move when the horizontal scale changes. Cached so
    // zooming can relayout in place instead of rebuilding the whole editor.
    std::unordered_map<std::uint64_t, Rml::Element*> prNoteElements_;
    std::unordered_map<std::uint64_t, std::pair<double, double>> prNoteSpans_;
    std::vector<std::pair<double, Rml::Element*>> prRulerLabels_;
    std::vector<std::pair<double, Rml::Element*>> prVlines_;
    std::vector<std::pair<double, Rml::Element*>> prBarLines_;
    Rml::Element* cursorNoteElement_ = nullptr;
    bool cursorNoteResize_ = false;

    std::set<std::uint64_t> selectedNotes_;
    // Notes the open note context menu acts on, and its velocity slider state.
    std::set<std::uint64_t> contextNotes_;
    std::map<std::uint64_t, float> velocityOriginal_;
    float velocityBase_ = 1.0f;
    float velocityPending_ = 1.0f;
    Rml::Element* velocityFill_ = nullptr;
    Rml::Element* velocityLabel_ = nullptr;

    std::map<std::uint64_t, MidiNote> dragNotesOriginal_;
    std::map<std::uint64_t, MidiNote> dragNotesPending_;
    std::uint64_t dragGrabNoteId_ = 0;
    double dragNoteGrabBeats_ = 0.0;

    std::uint64_t dragResizeId_ = 0;
    MidiNote dragResizeOriginal_;
    MidiNote dragResizePending_;

    bool boxMoved_ = false;
    float boxStartX_ = 0.0f;
    float boxStartY_ = 0.0f;
    std::set<std::uint64_t> boxBaseSelection_;
    std::set<AutomationClipId> boxBaseAutoSelection_;
    Rml::Element* boxElement_ = nullptr;
    Rml::Element* slotWindow_ = nullptr;
    Rml::Element* swTitle_ = nullptr;
    Rml::Element* swChain_ = nullptr;
    Rml::Element* swList_ = nullptr;
    Rml::Element* selectedHeader_ = nullptr;
    Rml::DataModelHandle model_handle_;

    bool backendReady_ = false;
    bool rmlReady_ = false;
    bool lastPlaying_ = false;
    bool lastMetronome_ = false;
    float lastPlayheadLeft_ = -1.0f;
    Rml::Element* loopOverlay_ = nullptr;
    Rml::Element* loopBar_ = nullptr;
    double loopDragAnchorBeats_ = 0.0;
    float loopDragAnchorX_ = 0.0f;
    bool loopDragMoved_ = false;
    bool loopDragSnap_ = true;

    double uiScale_ = 1.0;
    double pixelsPerSecond_ = 80.0;
    double prRowHeight_ = 15.0;
    double prPixelsPerBeat_ = 120.0;
    double prPendingScrollLeft_ = -1.0;  // Negative when no zoom scroll is waiting.
    double timelineBeats_ = 32.0;
    double timelineScrollX_ = 0.0;
    double timelineContentWidth_ = 0.0;
    double lastViewportWidth_ = -1.0;
    double timelineScrollAtGrab_ = 0.0;
    float timelineScrollGrabX_ = 0.0f;
    std::vector<Rml::Element*> laneViewports_;

    std::uint64_t lastRevision_ = 0;
    TrackId selectedTrack_ = 0;
    ClipId selectedClip_ = 0;
    std::set<ClipId> selectedClips_;
    std::set<AutomationClipId> selectedAutoClips_;
    // Keys currently held, used to suppress auto-repeat of global shortcuts.
    std::set<int> keysDown_;
    TrackId contextTrack_ = 0;
    TrackId contextPluginTrack_ = 0;
    std::uint64_t contextPluginSlot_ = 0;
    std::vector<PluginInfo> scannedPlugins_;

    SlotMode slotMode_ = SlotMode::None;
    TrackId slotTrack_ = 0;
    std::uint64_t slotFocus_ = 0;
    Rml::String lastPluginFilter_;
    Rml::String lastAutoFilter_;

    TrackId pianoTrack_ = 0;
    ClipId pianoClip_ = 0;

    bool recording_ = false;
    bool recordingAudio_ = false;
    // Pre-roll: while true, the transport plays and the metronome counts one
    // measure before the downbeat at countInEndBeat_. Audio capture opens at
    // that downbeat; instrument takes already capture from the count-in start.
    bool countInActive_ = false;
    // True for the whole take when it was armed with a count-in, so the stop
    // path knows it may trim unused count-in silence.
    bool recordingCountIn_ = false;
    bool recordingStartedPlayback_ = false;
    double countInEndBeat_ = 0.0;
    TrackId recordingTrack_ = 0;
    double recordingStartBeat_ = 0.0;
    std::vector<MidiNote> recordingNotes_;
    std::vector<AutomationPoint> recordingPitch_;
    std::map<int, std::pair<double, float>> activeNotes_;
    std::map<int, Rml::Element*> recordingActiveElements_;
    Rml::Element* recordingClipElement_ = nullptr;
    Rml::Element* recordingAutoRow_ = nullptr;
    Rml::Element* recordingAutoStrip_ = nullptr;
    std::size_t recordingPitchDrawn_ = 0;
    std::vector<Rml::Element*> recordingWaveElements_;
    std::vector<float> recordingWaveDisplay_;
    float recordingWaveScale_ = 0.0f;

    // One live preview per recorded audio channel, each on its routed track.
    struct AudioRecordPreview {
        TrackId track = 0;
        int channel = 0;
        Rml::Element* element = nullptr;
        std::vector<Rml::Element*> bars;
        std::vector<float> display;
        float scale = 0.0f;
    };
    std::vector<AudioRecordPreview> audioRecordPreviews_;

    Rml::ElementFormControlSelect* tsNumSelect_ = nullptr;
    Rml::ElementFormControlSelect* tsDenSelect_ = nullptr;
    Rml::ElementFormControl* tempoInput_ = nullptr;
    Rml::ElementFormControlSelect* midiSelect_ = nullptr;
    std::vector<MidiDeviceInfo> midiDevices_;
    std::uint64_t midiDeviceScanFrame_ = 0;
    Rml::ElementFormControlSelect* audioSelect_ = nullptr;
    std::vector<AudioDeviceInfo> audioDevices_;
    std::uint64_t audioDeviceScanFrame_ = 0;
    bool pluginEditorOpen_ = false;

    Rml::Element* exportDialog_ = nullptr;
    Rml::Element* exportModal_ = nullptr;
    Rml::Element* exportProgressFill_ = nullptr;
    std::string exportPath_;
    std::string exportPathProject_;  // projectPath_ that exportPath_ was chosen under
    std::unique_ptr<ExportSession> exportSession_;
    bool exporting_ = false;
    // Directory last saved to / opened from; Ctrl+S reuses it without prompting.
    std::string projectPath_;
    std::uint64_t savedVersion_ = 0;
    std::uint64_t savedTouchSerial_ = 0;
    bool recoveredUnsaved_ = false;
    double lastAutosave_ = 0.0;
    std::uint64_t autosavedVersion_ = 0;
    std::uint64_t autosavedTouchSerial_ = 0;
    std::string recoveredOriginalPath_;
    Rml::Element* recoverDialog_ = nullptr;
    PendingAction pendingAction_ = PendingAction::None;
    bool allowClose_ = false;
    std::string windowTitle_;
    Rml::Element* unsavedDialog_ = nullptr;
    Rml::Element* unsavedModal_ = nullptr;

    // Copy/paste buffers. MIDI notes are stored with startBeats relative to the
    // earliest copied note; clips likewise relative to the earliest clip start.
    std::vector<MidiNote> noteClipboard_;
    std::vector<Clip> clipClipboard_;

    Rml::Element* contextMenu_ = nullptr;
    Rml::Element* toast_ = nullptr;
    double toastUntil_ = 0.0;
    Rml::Element* keyboardWindow_ = nullptr;
    Rml::Element* keyboardKeys_ = nullptr;
    bool keyboardVisible_ = false;
    std::set<int> activeKeyboardPitches_;
    // True while the mouse button is held after pressing a key; dragging across
    // keys then moves the held note to whichever key is under the pointer.
    bool keyboardDragging_ = false;
    int keyboardDragPitch_ = -1;  // pitch held by the drag, -1 when off the keys
    // Computer-key playing is opt-in: a click on the keyboard window turns it
    // on, and a click elsewhere or Esc turns it off, since the mapped keys
    // clash with shortcuts.
    bool qwertyCapture_ = false;
    std::map<int, int> qwertyHeld_;  // GLFW key -> pitch it is holding
    int qwertyOctave_ = 0;  // Tab / Shift+Tab shift the computer keys by octaves
    Rml::Element* keyboardStatus_ = nullptr;

    Rml::Element* mixWindow_ = nullptr;
    Rml::Element* mixList_ = nullptr;
    bool mixVisible_ = false;
    Rml::Element* routeWindow_ = nullptr;
    Rml::Element* routeList_ = nullptr;
    bool routeVisible_ = false;
    int routeChannelCount_ = 2;

    // Automation target picker dialog.
    Rml::Element* autoWindow_ = nullptr;
    Rml::Element* autoList_ = nullptr;
    bool autoVisible_ = false;
    TrackId autoPickerTrack_ = 0;

    // Automation point editor dialog.
    Rml::Element* autoEditor_ = nullptr;
    Rml::Element* autoEditorHeader_ = nullptr;
    Rml::Element* autoEditorGrid_ = nullptr;
    Rml::Element* autoEditorRuler_ = nullptr;
    Rml::Element* autoEditorRulerContent_ = nullptr;
    Rml::Element* autoEditorPlayhead_ = nullptr;
    bool aePlayheadVisible_ = false;
    float lastAePlayheadLeft_ = -1.0f;
    Rml::Element* autoEditorScroll_ = nullptr;
    Rml::Element* autoEditorTitle_ = nullptr;
    Rml::Element* autoEditorValue_ = nullptr;
    TrackId autoEditTrack_ = 0;
    AutomationClipId autoEditClip_ = 0;
    double autoEditPxPerBeat_ = 96.0;
    double aePendingScrollLeft_ = -1.0;  // Negative when no zoom scroll is waiting.
    double autoEditGridBeats_ = 0.25;

    int autoDragPoint_ = -1;
    AutomationPoint autoDragOriginal_;
    AutomationPoint autoDragPending_;
    AutomationClip autoEditPreview_;
    bool autoPointDragging_ = false;

    // Automation strip resize/drag state.
    TrackId autoResizeTrack_ = 0;
    AutomationClipId autoResizeClip_ = 0;
    Rml::Element* autoResizeElement_ = nullptr;
    AutomationClip autoResizeOriginal_;
    AutomationClip autoResizePending_;

    TrackId autoMoveTrack_ = 0;
    AutomationClipId autoMoveClip_ = 0;
    Rml::Element* autoMoveElement_ = nullptr;
    AutomationClip autoMoveOriginal_;
    AutomationClip autoMovePending_;
    double autoMoveGrabBeats_ = 0.0;

    std::vector<Rml::Element*> autoRowElements_;

    std::map<std::string, std::vector<float>> peakCache_;

    std::vector<Rml::Element*> laneElements_;
    std::vector<FaderRef> faderRefs_;
    Rml::Element* highlightedLane_ = nullptr;
    Rml::Element* masterLane_ = nullptr;

    DragMode dragMode_ = DragMode::None;
    bool editorSeekAuto_ = false;

    TrackId dragTrack_ = 0;
    ClipId dragClip_ = 0;
    Rml::Element* dragElement_ = nullptr;
    Rml::Element* dragLane_ = nullptr;
    double dragGrabBeats_ = 0.0;
    double dragOriginalStart_ = 0.0;
    double dragPendingStart_ = 0.0;
    TrackId dragTargetTrack_ = 0;
    bool dragToNewTrack_ = false;
    bool dragGroup_ = false;
    bool dragCollapseOnClick_ = false;
    bool dragMoved_ = false;
    double dragGroupMinStart_ = 0.0;
    std::vector<DragClipRef> dragGroupClips_;
    std::vector<DragAutoRef> dragGroupAutos_;

    Rml::Element* windowDragElement_ = nullptr;
    float windowDragGrabX_ = 0.0f;
    float windowDragGrabY_ = 0.0f;
    double windowDragStartLeft_ = 0.0;
    double windowDragStartTop_ = 0.0;

    TrackId clipResizeTrack_ = 0;
    ClipId clipResizeClip_ = 0;
    Rml::Element* clipResizeElement_ = nullptr;
    Rml::Element* clipResizeContent_ = nullptr;
    Rml::Element* clipResizeLane_ = nullptr;
    Clip clipResizeOriginal_;
    Clip clipResizePending_;

    ParamId faderParam_ = kInvalidParamId;
    TrackId faderTrack_ = 0;
    Rml::Element* faderFill_ = nullptr;
    bool faderIsPan_ = false;
    float faderMin_ = 0.0f;
    float faderMax_ = 1.0f;
    float faderOldValue_ = 1.0f;
    float faderPendingValue_ = 1.0f;
};

} // namespace mxr
