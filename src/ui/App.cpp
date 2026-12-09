#include "ui/App.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/commands/MovePluginCommand.h"

#include <RmlUi/Core.h>

#include <GLFW/glfw3.h>

#include <filesystem>
#include <fstream>
#include <iterator>

#include "RmlUi_Backend.h"
#include "ui/PinchGesture.h"
#include "core/commands/AddClipCommand.h"
#include "core/commands/AddMidiNoteCommand.h"
#include "core/commands/AddPluginCommand.h"
#include "core/commands/AddTrackCommand.h"
#include "core/commands/CompoundCommand.h"
#include "core/commands/DuplicateTrackCommand.h"
#include "core/commands/MoveClipCommand.h"
#include "core/commands/MoveMidiNoteCommand.h"
#include "core/commands/RemoveClipCommand.h"
#include "core/commands/RemoveMidiNoteCommand.h"
#include "core/commands/RemovePluginCommand.h"
#include "core/commands/RemoveTrackCommand.h"
#include "core/commands/AddAutomationClipCommand.h"
#include "core/commands/AddPluginAutomationCommand.h"
#include "core/commands/RemoveAutomationClipCommand.h"
#include "core/commands/SetAutomationClipCommand.h"
#include "core/commands/SetInstrumentCommand.h"
#include "core/commands/SetParamCommand.h"
#include "core/commands/SetClipCommand.h"
#include "core/commands/SetTempoCommand.h"
#include "core/commands/SetTimeSignatureCommand.h"
#include "core/commands/SetTrackColorCommand.h"
#include "core/commands/SetTrackNameCommand.h"
#include "core/commands/SetAudioInputRouteCommand.h"
#include "core/commands/SetTrackOutputCommand.h"
#include "engine/Engine.h"
#include "engine/ExportAudio.h"
#include "engine/ProjectIO.h"
#include "ui/AssetPaths.h"
#include "ui/FileDialog.h"

#ifdef MXR_HAVE_VST3
#include "plugins/vst3/Vst3PluginHost.h"
#endif
#ifdef MXR_HAVE_CLAP
#include "plugins/clap/ClapPluginHost.h"
#endif

namespace mxr {
namespace {

constexpr int kDefaultLoopBars = 4;

// Set by SIGINT/SIGTERM so the frame loop exits and the normal shutdown runs
// (closing plugins) instead of the process dying mid-frame.
std::atomic<bool> g_quitSignal{false};

void handleQuitSignal(int) { g_quitSignal.store(true); }

// Queries the live key state: the backend's cached modifier state goes stale
// after a key release.
bool ctrlOrCmdHeld() {
    GLFWwindow* window = glfwGetCurrentContext();
    return window && (glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
                      glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS ||
                      glfwGetKey(window, GLFW_KEY_LEFT_SUPER) == GLFW_PRESS ||
                      glfwGetKey(window, GLFW_KEY_RIGHT_SUPER) == GLFW_PRESS);
}

bool altHeld() {
    GLFWwindow* window = glfwGetCurrentContext();
    return window && (glfwGetKey(window, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                      glfwGetKey(window, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS);
}

double nowSeconds() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

constexpr double kSnapBeats = 0.25;
// Zoom-dependent timeline grid: the finest of these (in quarter-note beats,
// then one bar) whose on-screen width is at least kMinGridDp.
constexpr double kGridDivisions[] = {0.25, 0.5, 1.0};
constexpr double kMinGridDp = 24.0;
// Smallest length an unsnapped (Alt) edge drag can shrink a clip or note to.
constexpr double kMinFreeBeats = 1.0 / 64.0;

constexpr int kPrLowNote = 24;   // C1
constexpr int kPrHighNote = 96;  // C7
constexpr int kPrRows = kPrHighNote - kPrLowNote + 1;

// ROYGBIV plus neutral tones. `border` accents the swatch and clip edge;
// `hover`/`selected` are lighter fills; `text` keeps the clip label legible on
// light colors.
struct TrackColorShade {
    const char* base;
    const char* border;
    const char* hover;
    const char* selected;
    const char* text;
};

const TrackColorShade kTrackColors[kTrackColorCount] = {
    {"#c0392b", "#e05a4a", "#cf4a3a", "#e15b4b", "#ffffff"}, // red
    {"#d2691e", "#e8894a", "#e07a2e", "#e98a4a", "#ffffff"}, // orange
    {"#c9a227", "#e0bc3a", "#d6b02f", "#e6c34a", "#2a2410"}, // yellow
    {"#2f9e44", "#40c057", "#37ad4c", "#48c95a", "#ffffff"}, // green
    {"#1c7ed6", "#4dabf7", "#2a8ce0", "#4dabf7", "#ffffff"}, // blue
    {"#5f3dc4", "#7c5cd6", "#6f4bd0", "#7c5cd6", "#ffffff"}, // indigo
    {"#9c36b5", "#c05ce0", "#ad44c6", "#c05ce0", "#ffffff"}, // violet
    {"#8b5a2b", "#a9713a", "#9c6733", "#b07a42", "#ffffff"}, // brown
    {"#d2b48c", "#e6cfa8", "#dcbf9a", "#e8d5b4", "#3a2f1f"}, // tan
    {"#ececf2", "#ffffff", "#f6f6fa", "#ffffff", "#2a2a30"}, // white
    {"#7a7f8a", "#9aa0ad", "#888d98", "#9aa0ad", "#14161c"}, // grey
    {"#23242c", "#454b63", "#2e3040", "#3a3d4d", "#ffffff"}, // black
};

const TrackColorShade& trackColorShade(int index) {
    if (index < 0 || index >= kTrackColorCount) index = 0;
    return kTrackColors[index];
}

bool isBlackKey(int pitch) {
    switch (((pitch % 12) + 12) % 12) {
        case 1:
        case 3:
        case 6:
        case 8:
        case 10:
            return true;
        default:
            return false;
    }
}

std::string px(double value) {
    return std::to_string(static_cast<int>(value)) + "px";
}

// Piano-roll note fill: the note colour faded toward the grid background as
// velocity drops, so quiet notes read dimmer. Set inline, so it overrides the
// stylesheet's fill (the border still comes from .pr-note / .selected).
void shadeNote(Rml::Element* element, float velocity, bool selected) {
    struct Rgb { float r, g, b; };
    constexpr Rgb kGrid{0x14, 0x16, 0x1e};
    constexpr Rgb kNote{0x4a, 0x68, 0xc8};
    constexpr Rgb kSelected{0xff, 0xd1, 0x66};
    const Rgb& full = selected ? kSelected : kNote;
    const float t = 0.25f + 0.75f * std::clamp(velocity, 0.0f, 1.0f);
    auto mix = [t](float a, float b) {
        return std::to_string(static_cast<int>(std::lround(a + (b - a) * t)));
    };
    element->SetProperty("background-color", "rgb(" + mix(kGrid.r, full.r) + "," +
                                                 mix(kGrid.g, full.g) + "," +
                                                 mix(kGrid.b, full.b) + ")");
}

std::string pct(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.3f%%", value);
    return buffer;
}

void openExternalUrl(const std::string& url) {
#if defined(_WIN32)
    const std::string command = "start \"\" \"" + url + "\"";
#elif defined(__APPLE__)
    const std::string command = "open \"" + url + "\"";
#else
    const std::string command = "xdg-open \"" + url + "\" >/dev/null 2>&1 &";
#endif
    const int result = std::system(command.c_str());
    (void)result;
}

struct QwertyKey {
    int glfwKey;
    int pitch;
    const char* label;
};

// Two piano rows: Z../ from C3 with sharps on the home row, and Q..] from
// middle C with sharps on the number row. Keys that fall between E/F and B/C
// (A, F, K, ', 1, 4, 8, -) have no black key and stay unmapped.
constexpr QwertyKey kQwertyKeys[] = {
    {GLFW_KEY_Z, 48, "Z"},          {GLFW_KEY_S, 49, "S"},         {GLFW_KEY_X, 50, "X"},
    {GLFW_KEY_D, 51, "D"},          {GLFW_KEY_C, 52, "C"},         {GLFW_KEY_V, 53, "V"},
    {GLFW_KEY_G, 54, "G"},          {GLFW_KEY_B, 55, "B"},         {GLFW_KEY_H, 56, "H"},
    {GLFW_KEY_N, 57, "N"},          {GLFW_KEY_J, 58, "J"},         {GLFW_KEY_M, 59, "M"},
    {GLFW_KEY_COMMA, 60, ","},      {GLFW_KEY_L, 61, "L"},         {GLFW_KEY_PERIOD, 62, "."},
    {GLFW_KEY_SEMICOLON, 63, ";"},  {GLFW_KEY_SLASH, 64, "/"},
    {GLFW_KEY_Q, 60, "Q"},          {GLFW_KEY_2, 61, "2"},         {GLFW_KEY_W, 62, "W"},
    {GLFW_KEY_3, 63, "3"},          {GLFW_KEY_E, 64, "E"},         {GLFW_KEY_R, 65, "R"},
    {GLFW_KEY_5, 66, "5"},          {GLFW_KEY_T, 67, "T"},         {GLFW_KEY_6, 68, "6"},
    {GLFW_KEY_Y, 69, "Y"},          {GLFW_KEY_7, 70, "7"},         {GLFW_KEY_U, 71, "U"},
    {GLFW_KEY_I, 72, "I"},          {GLFW_KEY_9, 73, "9"},         {GLFW_KEY_O, 74, "O"},
    {GLFW_KEY_0, 75, "0"},          {GLFW_KEY_P, 76, "P"},         {GLFW_KEY_LEFT_BRACKET, 77, "["},
    {GLFW_KEY_EQUAL, 78, "="},      {GLFW_KEY_RIGHT_BRACKET, 79, "]"},
};

constexpr int kKeyboardLowNote = 24;   // C1
constexpr int kKeyboardHighNote = 108; // C8
// Octave shifts that keep every mapped key (48..79 unshifted) on the keyboard.
constexpr int kQwertyMinOctave = -2;
constexpr int kQwertyMaxOctave = 2;

int qwertyPitch(int glfw_key, int octave) {
    for (const QwertyKey& entry : kQwertyKeys) {
        if (entry.glfwKey == glfw_key) return entry.pitch + 12 * octave;
    }
    return -1;
}

// Upper-row label first so overlapping keys read top-down like the keyboard.
std::string qwertyLabel(int pitch, int octave) {
    std::string label;
    for (auto it = std::rbegin(kQwertyKeys); it != std::rend(kQwertyKeys); ++it) {
        if (it->pitch + 12 * octave != pitch) continue;
        if (!label.empty()) label += "<br/>";
        label += it->label;
    }
    return label;
}

GLFWkeyfun g_backendKeyCallback = nullptr;

Rml::String formatTime(double seconds) {
    if (seconds < 0.0) seconds = 0.0;
    const int total = static_cast<int>(seconds);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%d:%02d", total / 60, total % 60);
    return buffer;
}

// Fine 1/16 snap for things placed at the playhead (recording start, paste,
// new clips), where moving to the nearest half bar would shift them noticeably.
double snapFine(double beats) {
    return std::round(beats / kSnapBeats) * kSnapBeats;
}

std::string printableUidPrefix(const std::string& uid) {
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    std::string text;
    for (std::size_t i = 0; i + 1 < uid.size(); i += 2) {
        const int hi = hex(uid[i]);
        const int lo = hex(uid[i + 1]);
        if (hi < 0 || lo < 0) break;
        const int byte = (hi << 4) | lo;
        if (byte < 32 || byte >= 127) break;
        text.push_back(static_cast<char>(byte));
    }
    return text;
}

// Builds the shortest per-UID suffix that tells plugins sharing a display name
// apart, preferring the printable text baked into the UID (e.g. "VST"/"VSE").
std::vector<std::string> disambiguateUids(const std::vector<std::string>& uids) {
    std::vector<std::string> bases;
    bases.reserve(uids.size());
    for (const std::string& uid : uids) {
        std::string text = printableUidPrefix(uid);
        bases.push_back(text.empty() ? uid.substr(0, 6) : std::move(text));
    }

    std::size_t maxLen = 0;
    for (const std::string& base : bases) maxLen = std::max(maxLen, base.size());

    for (std::size_t len = 3; len <= maxLen; ++len) {
        std::set<std::string> seen;
        bool unique = true;
        for (const std::string& base : bases) {
            if (base.size() < len || !seen.insert(base.substr(0, len)).second) {
                unique = false;
                break;
            }
        }
        if (unique) {
            std::vector<std::string> out;
            out.reserve(bases.size());
            for (const std::string& base : bases) out.push_back(base.substr(0, len));
            return out;
        }
    }

    std::vector<std::string> out;
    out.reserve(bases.size());
    for (std::size_t i = 0; i < bases.size(); ++i) out.push_back(std::to_string(i + 1));
    return out;
}

} // namespace

App::App(Project& project, Engine& engine)
    : project_(project), engine_(engine), undo_(project) {
    instance_ = this;
#ifdef MXR_HAVE_VST3
    pluginHosts_.push_back(std::make_unique<Vst3PluginHost>());
#endif
#ifdef MXR_HAVE_CLAP
    pluginHosts_.push_back(std::make_unique<ClapPluginHost>());
#endif
    for (auto& host : pluginHosts_) engine_.addPluginHost(host.get());
}

App::~App() { shutdown(); }

bool App::init() {
    if (!Backend::Initialize("mxr", 1280, 720, true)) return false;
    backendReady_ = true;

    // The backend renders at the framebuffer resolution and scales density
    // independent (`dp`) lengths by this ratio, so scale our own pixel-space
    // layout constants to match on high-DPI displays.
    if (GLFWwindow* window = glfwGetCurrentContext()) {
        float contentScale = 1.0f;
        glfwGetWindowContentScale(window, &contentScale, nullptr);
        if (contentScale > 0.0f) uiScale_ = contentScale;
        startPinchMonitor(window);
        g_backendKeyCallback = glfwSetKeyCallback(window, &App::glfwKeyCallback);
        glfwSetWindowCloseCallback(window, &App::glfwCloseCallback);

        // Open filling the monitor's work area. The backend applies the real
        // framebuffer size to the context on the first frame, so this takes
        // effect without a hardcoded size.
        glfwMaximizeWindow(window);
    }
    pixelsPerSecond_ = 80.0 * uiScale_;
    prRowHeight_ = 15.0 * uiScale_;
    prPixelsPerBeat_ = 120.0 * uiScale_;

    Rml::SetSystemInterface(Backend::GetSystemInterface());
    Rml::SetRenderInterface(Backend::GetRenderInterface());
    if (!Rml::Initialise()) return false;
    rmlReady_ = true;

    Rml::LoadFontFace(fontDirectory() + "/LatoLatin-Regular.ttf");
    Rml::LoadFontFace(fontDirectory() + "/LatoLatin-Bold.ttf");

    context_ = Rml::CreateContext("main", Rml::Vector2i(1280, 720));
    if (!context_) return false;

    model_.sample_rate = static_cast<int>(engine_.sampleRate());
    model_.position_text = formatTime(
        timeAt(project_.tempoChanges(), project_.transport().positionBeats.load()));

    Rml::DataModelConstructor constructor = context_->CreateDataModel("ui");
    if (!constructor) return false;

    constructor.Bind("play_label", &model_.play_label);
    constructor.Bind("position_text", &model_.position_text);
    constructor.Bind("sample_rate", &model_.sample_rate);
    constructor.Bind("undo_depth", &model_.undo_depth);
    constructor.Bind("redo_depth", &model_.redo_depth);
    constructor.Bind("plugin_status", &model_.plugin_status);
    constructor.Bind("plugin_filter", &model_.plugin_filter);
    constructor.Bind("auto_filter", &model_.auto_filter);

    constructor.BindEventCallback(
        "toggle_play", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            Transport& t = project_.transport();
            t.playing.store(!t.playing.load());
        });
    constructor.BindEventCallback(
        "toggle_metronome", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            Transport& t = project_.transport();
            t.metronome.store(!t.metronome.load());
        });
    constructor.BindEventCallback(
        "midi_device_changed",
        [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
            const Rml::String id = event.GetParameter<Rml::String>("value", "");
            engine_.selectMidiDevice(id);
        });
    constructor.BindEventCallback(
        "audio_device_changed",
        [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
            const Rml::String id = event.GetParameter<Rml::String>("value", "");
            engine_.selectAudioInputDevice(id);
            routeChannelCount_ = engine_.audioInputChannelCount();
            if (routeChannelCount_ <= 0) routeChannelCount_ = 2;
            if (routeChannelCount_ > 64) routeChannelCount_ = 64;
            if (routeVisible_) buildAudioRouteWindow();
        });
    constructor.BindEventCallback(
        "close_piano_roll", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            closePianoRoll();
        });
    constructor.BindEventCallback(
        "quantize_notes", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            quantizeNotes();
        });
    constructor.BindEventCallback(
        "grid_changed",
        [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
            applyGridDivision(event.GetParameter<Rml::String>("value", ""));
        });
    constructor.BindEventCallback(
        "close_automation",
        [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            closeAutomationPicker();
        });
    constructor.BindEventCallback(
        "close_ae", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            closeAutomationEditor();
        });
    constructor.BindEventCallback(
        "ae_grid_changed",
        [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
            autoEditGridBeats_ = gridBeatsForLabel(event.GetParameter<Rml::String>("value", "1/16"));
            buildAutomationEditor();
        });
    constructor.BindEventCallback(
        "ae_clear", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            if (autoEditClip_ == 0) return;
            const AutomationClip* clip = project_.findAutomationClip(autoEditTrack_, autoEditClip_);
            if (!clip || clip->points.empty()) return;
            AutomationClip edited = *clip;
            edited.points.clear();
            undo_.perform(std::make_unique<SetAutomationClipCommand>(autoEditTrack_, edited,
                                                                     "Clear automation"));
        });
    constructor.BindEventCallback(
        "time_sig_changed", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            applyTimeSignatureFromUi();
        });
    constructor.BindEventCallback(
        "tempo_changed", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            applyTempoFromUi();
        });
    constructor.BindEventCallback(
        "remove_clip", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            removeSelection();
        });
    constructor.BindEventCallback(
        "undo", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { undo_.undo(); });
    constructor.BindEventCallback(
        "redo", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { undo_.redo(); });
    constructor.BindEventCallback(
        "scan_plugins", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            scanPlugins();
        });
    constructor.BindEventCallback(
        "save_project", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            saveProjectToChosen();
        });
    constructor.BindEventCallback(
        "open_project", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            if (isDirty()) {
                promptUnsaved(PendingAction::Open);
            } else {
                openProjectFromPicker();
            }
        });
    constructor.BindEventCallback(
        "recover_restore", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            resolveRecovery(true);
        });
    constructor.BindEventCallback(
        "recover_discard", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            resolveRecovery(false);
        });
    constructor.BindEventCallback(
        "unsaved_save", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            resolveUnsaved(true, true);
        });
    constructor.BindEventCallback(
        "unsaved_discard", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            resolveUnsaved(false, true);
        });
    constructor.BindEventCallback(
        "unsaved_cancel", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            resolveUnsaved(false, false);
        });
    constructor.BindEventCallback(
        "toggle_keyboard", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            toggleKeyboard();
        });
    constructor.BindEventCallback(
        "toggle_mix", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            toggleMix();
        });
    constructor.BindEventCallback(
        "close_mix", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            closeMix();
        });
    constructor.BindEventCallback(
        "toggle_audio_route", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            toggleAudioRoute();
        });
    constructor.BindEventCallback(
        "close_audio_route", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            closeAudioRoute();
        });
    constructor.BindEventCallback(
        "export_audio", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            openExportDialog();
        });
    constructor.BindEventCallback(
        "export_cancel", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            closeExportDialog();
        });
    constructor.BindEventCallback(
        "export_browse", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            browseExportPath();
        });
    constructor.BindEventCallback(
        "export_confirm", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            runExport();
        });
    constructor.BindEventCallback(
        "export_sponsor", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            openExternalUrl("https://github.com/sponsors/wbf22");
        });
    constructor.BindEventCallback(
        "close_slot_window", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
            closeSlotWindow();
        });

    model_handle_ = constructor.GetModelHandle();

    document_ = context_->LoadDocument(assetDirectory() + "/main.rml");
    if (!document_) return false;

    ruler_ = document_->GetElementById("ruler");
    rulerTicks_ = document_->GetElementById("ruler-ticks");
    rulerClip_ = document_->GetElementById("ruler-clip");
    loopBar_ = document_->GetElementById("loop-bar");
    playhead_ = document_->GetElementById("playhead");
    playheadClip_ = document_->GetElementById("playhead-clip");
    loopOverlay_ = document_->GetElementById("loop-overlay");
    rows_ = document_->GetElementById("track-rows");
    metronomeBtn_ = document_->GetElementById("metronome-btn");
    timeline_ = document_->GetElementById("timeline");
    timelineHScroll_ = document_->GetElementById("timeline-hscroll");
    timelineThumb_ = document_->GetElementById("timeline-thumb");
    pianoRoll_ = document_->GetElementById("piano-roll");
    prHeader_ = document_->GetElementById("pr-header");
    prKeys_ = document_->GetElementById("pr-keys");
    prGrid_ = document_->GetElementById("pr-grid");
    prScroll_ = document_->GetElementById("pr-scroll");
    prRuler_ = document_->GetElementById("pr-ruler");
    prRulerContent_ = document_->GetElementById("pr-ruler-content");
    prGridSelect_ = document_->GetElementById("pr-grid-select");
    tsNumSelect_ =
        rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("ts-num"));
    tsDenSelect_ =
        rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("ts-den"));
    tempoInput_ =
        rmlui_dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("tempo-input"));
    midiSelect_ =
        rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("midi-device"));
    audioSelect_ =
        rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("audio-device"));
    slotWindow_ = document_->GetElementById("slot-window");
    swTitle_ = document_->GetElementById("sw-title");
    swChain_ = document_->GetElementById("sw-chain");
    swList_ = document_->GetElementById("sw-list");
    keyboardWindow_ = document_->GetElementById("keyboard");
    keyboardKeys_ = document_->GetElementById("keyboard-keys");
    keyboardStatus_ = document_->GetElementById("keyboard-status");
    mixWindow_ = document_->GetElementById("mix-window");
    mixList_ = document_->GetElementById("mix-list");
    routeWindow_ = document_->GetElementById("route-window");
    routeList_ = document_->GetElementById("route-list");
    exportDialog_ = document_->GetElementById("export-dialog");
    exportModal_ = document_->GetElementById("export-modal");
    exportProgressFill_ = document_->GetElementById("ex-progress-fill");
    contextMenu_ = document_->GetElementById("context-menu");
    toast_ = document_->GetElementById("toast");
    unsavedDialog_ = document_->GetElementById("unsaved-dialog");
    unsavedModal_ = document_->GetElementById("unsaved-modal");
    recoverDialog_ = document_->GetElementById("recover-dialog");
    autoWindow_ = document_->GetElementById("auto-window");
    autoList_ = document_->GetElementById("auto-list");
    autoEditor_ = document_->GetElementById("auto-editor");
    autoEditorHeader_ = document_->GetElementById("ae-header");
    autoEditorGrid_ = document_->GetElementById("ae-grid");
    autoEditorRuler_ = document_->GetElementById("ae-ruler");
    autoEditorRulerContent_ = document_->GetElementById("ae-ruler-content");
    autoEditorScroll_ = document_->GetElementById("ae-scroll");
    autoEditorTitle_ = document_->GetElementById("ae-title");
    autoEditorValue_ = document_->GetElementById("ae-value");
    if (!ruler_ || !playhead_ || !rows_ || !timeline_ || !pianoRoll_ || !prKeys_ || !prGrid_)
        return false;

    ruler_->AddEventListener("mousedown", this);
    ruler_->AddEventListener("dblclick", this);
    if (rows_) rows_->AddEventListener("mousedown", this);
    if (timeline_) timeline_->AddEventListener("mousescroll", this);
    if (timelineThumb_) timelineThumb_->AddEventListener("mousedown", this);
    if (timelineHScroll_) timelineHScroll_->AddEventListener("mousedown", this);
    prGrid_->AddEventListener("dblclick", this);
    prGrid_->AddEventListener("mousedown", this);
    if (prHeader_) prHeader_->AddEventListener("mousedown", this);
    if (autoEditorHeader_) autoEditorHeader_->AddEventListener("mousedown", this);
    if (autoEditorGrid_) {
        autoEditorGrid_->AddEventListener("dblclick", this);
        autoEditorGrid_->AddEventListener("mousedown", this);
    }
    if (autoEditorScroll_) autoEditorScroll_->AddEventListener("mousescroll", this);
    if (autoEditorRuler_) autoEditorRuler_->AddEventListener("mousescroll", this);
    if (prScroll_) prScroll_->AddEventListener("mousescroll", this);
    if (prKeys_) prKeys_->AddEventListener("mousescroll", this);
    if (prRuler_) {
        prRuler_->AddEventListener("mousescroll", this);
        prRuler_->AddEventListener("mousedown", this);
    }
    if (autoEditorRuler_) autoEditorRuler_->AddEventListener("mousedown", this);
    // Key/mouse events are dispatched to the context root when nothing is
    // focused, so listen there rather than on the document element.
    Rml::Element* event_root = context_->GetRootElement();
    event_root->AddEventListener("mousemove", this);
    event_root->AddEventListener("mouseup", this);
    event_root->AddEventListener("keydown", this);
    event_root->AddEventListener("keyup", this);
    // Capture phase so every click is seen, even ones a target handler stops.
    event_root->AddEventListener("mousedown", this, true);

    buildRulerTicks();
    rebuildTimeline();
    if (!project_.tracks().empty()) selectTrack(project_.tracks().front().id);
    buildKeyboard();
    engine_.rebuildPlan(project_);
    offerRecovery();

    document_->Show();

    scanPlugins();
    refreshMidiDevices();
    refreshAudioDevices();

    exportPath_ = defaultExportPath();
    exportPathProject_ = projectPath_;
    lastPlaying_ = project_.transport().playing.load();
    return true;
}

void App::shutdown() {
    context_ = nullptr;
    document_ = nullptr;
    timeline_ = ruler_ = playhead_ = playheadClip_ = rows_ = nullptr;
    rulerTicks_ = loopBar_ = loopOverlay_ = nullptr;
    pianoRoll_ = prKeys_ = prGrid_ = prScroll_ = prRuler_ = prRulerContent_ = prHeader_ = nullptr;
    prPlayhead_ = nullptr;
    autoEditorGrid_ = autoEditorRuler_ = autoEditorRulerContent_ = autoEditorPlayhead_ = nullptr;
    slotWindow_ = swTitle_ = swChain_ = swList_ = nullptr;
    keyboardWindow_ = keyboardKeys_ = keyboardStatus_ = nullptr;
    mixWindow_ = mixList_ = nullptr;
    routeWindow_ = routeList_ = nullptr;
    exportDialog_ = nullptr;
    exportModal_ = nullptr;
    exportProgressFill_ = nullptr;
    exportSession_.reset();
    exporting_ = false;
    selectedHeader_ = nullptr;
    dragElement_ = dragLane_ = highlightedLane_ = masterLane_ = faderFill_ = nullptr;
    windowDragElement_ = nullptr;
    laneElements_.clear();
    faderRefs_.clear();
    // Close plugin editors while the window system is still up.
    engine_.releaseAllPlugins();
    if (rmlReady_) {
        Rml::Shutdown();
        rmlReady_ = false;
    }
    if (backendReady_) {
        stopPinchMonitor();
        Backend::Shutdown();
        backendReady_ = false;
    }
}

App* App::instance_ = nullptr;

void App::glfwCloseCallback(GLFWwindow* window) {
    App* self = instance_;
    if (!self || self->allowClose_ || !self->isDirty() || self->exporting_) return;
    glfwSetWindowShouldClose(window, GLFW_FALSE);
    self->promptUnsaved(PendingAction::Quit);
}

void App::glfwKeyCallback(GLFWwindow* window, int key, int scancode, int action, int mods) {
    if (instance_ && !instance_->exporting_ && instance_->handleQwertyKey(key, action, mods)) return;
    if (g_backendKeyCallback) g_backendKeyCallback(window, key, scancode, action, mods);
}

bool App::keyDownCallback(Rml::Context* /*context*/, Rml::Input::KeyIdentifier key,
                          int key_modifier, float /*dp_ratio*/, bool priority) {
    if (!instance_ || !priority) return true;

    const bool ctrl = (key_modifier & Rml::Input::KM_CTRL) != 0;
    const bool shift = (key_modifier & Rml::Input::KM_SHIFT) != 0;
    bool cmd = false;
    if (GLFWwindow* window = glfwGetCurrentContext()) {
        cmd = glfwGetKey(window, GLFW_KEY_LEFT_SUPER) == GLFW_PRESS ||
              glfwGetKey(window, GLFW_KEY_RIGHT_SUPER) == GLFW_PRESS;
    }
    const bool mod = ctrl || cmd;
    App* self = instance_;

    // Ignore shortcuts while an export render owns the engine.
    if (self->exporting_) return true;

    if (mod && key == Rml::Input::KI_S) {
        self->saveProjectToChosen();
        return false;
    }
    if (mod && key == Rml::Input::KI_Z) {
        if (shift) {
            self->undo_.redo();
        } else {
            self->undo_.undo();
        }
        return false;
    }

    // Leave everything below to a focused text field so typing/editing works.
    Rml::Element* focused = self->context_ ? self->context_->GetFocusElement() : nullptr;
    if (focused && focused->GetTagName() == "input") return true;

    // Auto-repeat delivers repeated key-downs for a held key; act only on the
    // first one. `keyup` (handled in ProcessEvent) clears the flag.
    const int keyId = static_cast<int>(key);
    const bool alreadyDown = self->keysDown_.count(keyId) > 0;
    auto claim = [&]() { self->keysDown_.insert(keyId); };

    if (mod && key == Rml::Input::KI_C) {
        if (!alreadyDown) {
            self->copySelection();
            claim();
        }
        return false;
    }
    if (mod && key == Rml::Input::KI_V) {
        if (!alreadyDown) {
            self->pasteClipboard();
            claim();
        }
        return false;
    }
    if (key == Rml::Input::KI_SPACE) {
        if (!alreadyDown) {
            Transport& t = self->project_.transport();
            t.playing.store(!t.playing.load());
            claim();
        }
        return false;
    }
    if (!mod && (key == Rml::Input::KI_HOME || key == Rml::Input::KI_RETURN)) {
        if (!alreadyDown) {
            self->project_.transport().positionBeats.store(0.0);
            self->lastPlayheadLeft_ = -1.0f;
            self->timelineScrollX_ = 0.0;
            self->applyTimelineScroll();
            claim();
        }
        return false;
    }
    if (!mod && !shift && key == Rml::Input::KI_L) {
        if (!alreadyDown) {
            Transport& t = self->project_.transport();
            if (t.loopEndBeats.load() - t.loopStartBeats.load() > 1e-6) {
                t.loopEnabled.store(!t.loopEnabled.load());
                self->updateLoopRegion();
                self->showToast(t.loopEnabled.load() ? "Loop on" : "Loop off");
            } else {
                const BarRange bars =
                    self->project_.barRangeAt(t.positionBeats.load(), kDefaultLoopBars);
                t.loopStartBeats.store(bars.startBeats);
                t.loopEndBeats.store(bars.endBeats);
                t.loopEnabled.store(true);
                self->updateLoopRegion();
                self->showToast("Loop on");
            }
            claim();
        }
        return false;
    }
    if (!mod && !shift && key == Rml::Input::KI_K) {
        if (!alreadyDown) {
            Transport& t = self->project_.transport();
            t.metronome.store(!t.metronome.load());
            self->showToast(t.metronome.load() ? "Metronome on" : "Metronome off");
            claim();
        }
        return false;
    }
    if (shift && key == Rml::Input::KI_D) {
        if (!alreadyDown) {
            self->duplicateSelection();
            claim();
        }
        return false;
    }
    if (key == Rml::Input::KI_DELETE || key == Rml::Input::KI_BACK) {
        if (!alreadyDown) {
            if (!self->selectedNotes_.empty() && self->pianoClip_ != 0) {
                self->deleteSelectedNotes();
            } else {
                self->removeSelection();
            }
            claim();
        }
        return false;
    }
    return true;
}

int App::run() {
    if (!init()) return 1;

#if !defined(_WIN32)
    struct sigaction action {};
    action.sa_handler = &handleQuitSignal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGHUP, &action, nullptr);
#endif

    // Frame pacing is manual so the loop keeps turning even if the window gets
    // occluded (see the vsync toggle in frame()).
    using Clock = std::chrono::steady_clock;
    auto nextFrame = Clock::now();
    while (Backend::ProcessEvents(context_, &App::keyDownCallback)) {
        if (g_quitSignal.load()) {
            // Not a user-confirmed quit, so keep the autosave for recovery.
            return 0;
        }
        frame();
        nextFrame += std::chrono::milliseconds(16);
        if (nextFrame > Clock::now()) {
            std::this_thread::sleep_until(nextFrame);
        } else {
            nextFrame = Clock::now();
        }
    }
    // A clean exit: the user saved or chose to discard, so nothing to recover.
    clearRecovery();
    return 0;
}

void App::frame() {
    // While an export is running the device is stopped and the engine is busy
    // rendering; skip the normal per-frame engine work and just advance the
    // render (and repaint the progress bar) so the UI stays responsive.
    if (exporting_) {
        stepExportFrame();
        context_->Update();
        present();
        return;
    }

    syncModel();
    updateWindowTitle();
    autosaveTick();

    if (project_.revision() != lastRevision_ && !isEditingTrackName()) {
        engine_.rebuildPlan(project_);
        buildRulerTicks();
        rebuildTimeline();
        if (pianoClip_ != 0) buildPianoRoll();
        if (slotMode_ != SlotMode::None) buildSlotWindow();
        if (mixVisible_) buildMixWindow();
        if (routeVisible_) buildAudioRouteWindow();
        if (autoVisible_) buildAutomationPicker();
        if (autoEditClip_ != 0 && !autoPointDragging_) buildAutomationEditor();
    }
    if (autoVisible_ && model_.auto_filter != lastAutoFilter_) {
        lastAutoFilter_ = model_.auto_filter;
        buildAutomationPicker();
    }
    if (slotMode_ != SlotMode::None && model_.plugin_filter != lastPluginFilter_) {
        lastPluginFilter_ = model_.plugin_filter;
        buildBrowserList();
    }
    if (recording_ && !project_.transport().playing.load()) stopRecording();
    // Finish the count-in pre-roll and switch to capturing at the downbeat.
    // Instrument takes keep any notes captured during the count-in; audio
    // capture begins here so the metronome clicks are not recorded.
    if (countInActive_ && project_.transport().playing.load() &&
        project_.transport().positionBeats.load() >= countInEndBeat_) {
        countInActive_ = false;
        // The count-in is visually silent, so the strip only appears now. If no
        // instrument notes were played before the downbeat, start it at the
        // record position instead of the count-in; otherwise keep the early take.
        if (recordingCountIn_ && !recordingAudio_ && !recordingPlayedDuringCountIn()) {
            recordingStartBeat_ = countInEndBeat_;
        }
        beginRecordingCapture();
        ensureRecordingPreview();
        // The strip only exists from here, so draw any notes captured early.
        if (recordingClipElement_ && recordingStartBeat_ < countInEndBeat_) {
            const double now = project_.transport().positionBeats.load();
            for (const MidiNote& note : recordingNotes_) {
                appendRecordingNote(note.pitch, note.startBeats, note.lengthBeats);
            }
            for (const auto& active : activeNotes_) {
                recordingActiveElements_[active.first] = appendRecordingNote(
                    active.first, active.second.first,
                    std::max(0.02, now - active.second.first));
            }
        }
    }
    pollMidiInput();
    if (recordingAudio_) engine_.pollAudioRecording();
    engine_.pollPluginEditors();

    // While a plugin editor is open, drop vsync: an occluded-window swap can
    // block the frame loop, which would starve the editor's host-driven event
    // loop and leave it unresponsive until the window is moved. Normal mxr keeps
    // vsync for smooth presentation.
    const bool editorOpen = engine_.hasOpenPluginEditor();
    if (editorOpen != pluginEditorOpen_) {
        pluginEditorOpen_ = editorOpen;
        if (GLFWwindow* window = glfwGetCurrentContext()) {
            glfwSwapInterval(editorOpen ? 0 : 1);
        }
    }

    applyPinchZoom();
    updateTimelineExtent();

    // Periodically rescan so hotplugged MIDI devices show up in the picker.
    if (++midiDeviceScanFrame_ >= 60) {
        midiDeviceScanFrame_ = 0;
        refreshMidiDevices();
    }
    // Audio device enumeration is heavier, so scan less often.
    if (++audioDeviceScanFrame_ >= 300) {
        audioDeviceScanFrame_ = 0;
        refreshAudioDevices();
    }

    const double viewport = rulerClip_ ? rulerClip_->GetClientWidth() : 0.0;
    if (std::fabs(viewport - lastViewportWidth_) > 0.5) {
        lastViewportWidth_ = viewport;
        refreshTimelineWidth();
    }
    if (project_.transport().playing.load()) followPlayhead();
    updateRecordingPreview();

    engine_.setArmedTrack(recording_ ? recordingTrack_ : selectedTrack_);
    engine_.setRecordingTrack(recording_ && !recordingAudio_ ? recordingTrack_ : 0);
    engine_.syncTrackGains(project_);
    syncTrackHeaders();
    updatePlayhead();
    updateLoopRegion();
    updateEditorPlayheads();
    context_->Update();

    // Rebuilding the timeline recreates the lane viewports, so any scroll set
    // before layout is clamped to zero (the new content has no width yet).
    // Reapply once layout has run so the horizontal offset survives edits.
    applyTimelineScroll();

    if (toast_ && toastUntil_ > 0.0 && nowSeconds() >= toastUntil_) {
        toastUntil_ = 0.0;
        toast_->SetClass("hidden", true);
    }

    // A zoom resizes the editor grids, and SetScrollLeft clamps to the laid-out
    // width, so the new offset can only be applied once layout has run.
    if (prPendingScrollLeft_ >= 0.0) {
        if (prScroll_) {
            prScroll_->SetScrollLeft(static_cast<float>(prPendingScrollLeft_));
            if (prRuler_) prRuler_->SetScrollLeft(prScroll_->GetScrollLeft());
        }
        prPendingScrollLeft_ = -1.0;
    }
    if (aePendingScrollLeft_ >= 0.0) {
        if (autoEditorScroll_) {
            autoEditorScroll_->SetScrollLeft(static_cast<float>(aePendingScrollLeft_));
            if (autoEditorRuler_) autoEditorRuler_->SetScrollLeft(autoEditorScroll_->GetScrollLeft());
        }
        aePendingScrollLeft_ = -1.0;
    }

    if (prCenterPending_ && prScroll_ && prGrid_) {
        prCenterPending_ = false;
        const float viewH = prScroll_->GetClientHeight();
        const float contentH = prGrid_->GetClientHeight();
        const float rowTop =
            static_cast<float>(kPrHighNote - prCenterPitch_) * static_cast<float>(prRowHeight_);
        const float top = std::clamp(
            rowTop + static_cast<float>(prRowHeight_) * 0.5f - viewH * 0.5f,
            0.0f, std::max(0.0f, contentH - viewH));
        prScroll_->SetScrollTop(top);
        if (prKeys_) prKeys_->SetScrollTop(top);
    }
    // Plugins with an OpenGL editor (e.g. Dragonfly, which runs its Pugl UI on
    // this thread through our IRunLoop) make their GL context current and leave
    // it that way, which would send RmlUi's drawing into the wrong context and
    // leave the mxr window frozen. Re-make our context current before drawing.
    present();
}

void App::present() {
    if (GLFWwindow* window = glfwGetCurrentContext()) {
        glfwMakeContextCurrent(window);
    }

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

    const bool metronome = t.metronome.load();
    if (metronome != lastMetronome_) {
        lastMetronome_ = metronome;
        if (metronomeBtn_) metronomeBtn_->SetClass("active", metronome);
    }

    model_.position_text = formatTime(timeAt(project_.tempoChanges(), t.positionBeats.load()));
    model_handle_.DirtyVariable("position_text");

    // The tempo field edits the tempo in effect at the playhead; mirror it here
    // and keep the transport's tempo updated for anything that still reads it.
    t.tempo.store(project_.tempoAt(t.positionBeats.load()));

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

    syncTimeSignatureControls();
    syncTempoControl();
}

void App::refreshMidiDevices() {
    if (!midiSelect_) return;

    std::vector<MidiDeviceInfo> devices = engine_.listMidiDevices();
    if (devices == midiDevices_ && midiSelect_->GetNumOptions() > 0) return;
    midiDevices_ = std::move(devices);

    midiSelect_->RemoveAll();
    for (const MidiDeviceInfo& device : midiDevices_) {
        midiSelect_->Add(device.name, device.id);
    }

    const std::string current = engine_.midiDeviceId();
    const bool available = std::any_of(
        midiDevices_.begin(), midiDevices_.end(),
        [&current](const MidiDeviceInfo& device) { return device.id == current; });

    std::string selected = current;
    if (!available) selected = midiDevices_.empty() ? std::string() : midiDevices_.front().id;
    if (selected != current) engine_.selectMidiDevice(selected);
    if (!selected.empty()) midiSelect_->SetValue(selected);
}

void App::refreshAudioDevices() {
    if (!audioSelect_) return;

    std::vector<AudioDeviceInfo> devices = engine_.listAudioInputDevices();
    if (devices == audioDevices_ && audioSelect_->GetNumOptions() > 0) return;
    audioDevices_ = std::move(devices);

    audioSelect_->RemoveAll();
    for (const AudioDeviceInfo& device : audioDevices_) {
        audioSelect_->Add(device.name, device.id);
    }

    const std::string current = engine_.audioInputDeviceId();
    const bool available = std::any_of(
        audioDevices_.begin(), audioDevices_.end(),
        [&current](const AudioDeviceInfo& device) { return device.id == current; });

    std::string selected = current;
    if (!available) selected = audioDevices_.empty() ? std::string() : audioDevices_.front().id;
    if (selected != current) engine_.selectAudioInputDevice(selected);
    if (!selected.empty()) audioSelect_->SetValue(selected);
}

void App::syncTimeSignatureControls() {
    if (!tsNumSelect_ || !tsDenSelect_) return;
    const TimeSignature ts =
        project_.timeSignatureAt(project_.transport().positionBeats.load());
    const std::string numerator = std::to_string(ts.numerator);
    const std::string denominator = std::to_string(ts.denominator);
    if (tsNumSelect_->GetValue() != numerator) tsNumSelect_->SetValue(numerator);
    if (tsDenSelect_->GetValue() != denominator) tsDenSelect_->SetValue(denominator);

}

void App::applyTimeSignatureFromUi() {
    if (!tsNumSelect_ || !tsDenSelect_) return;

    int numerator = 4;
    int denominator = 4;
    try {
        numerator = std::stoi(tsNumSelect_->GetValue());
        denominator = std::stoi(tsDenSelect_->GetValue());
    } catch (...) {
        return;
    }

    const double position = std::max(0.0, project_.transport().positionBeats.load());
    const TimeSignature current = project_.timeSignatureAt(position);
    if (current.numerator == numerator && current.denominator == denominator) return;

    undo_.perform(std::make_unique<SetTimeSignatureCommand>(position, numerator, denominator));
}

double App::beatToX(double beats) const {
    return timeAt(project_.tempoChanges(), beats) * pixelsPerSecond_;
}

double App::xToBeat(double x) const {
    return beatsAtTime(project_.tempoChanges(), x / pixelsPerSecond_);
}

double App::gridBeatsAt(double beats) const {
    const double tempo = project_.tempoAt(std::max(0.0, beats));
    const double scale = uiScale_ > 0.0 ? uiScale_ : 1.0;
    const double dpPerBeat = tempo > 0.0 ? pixelsPerSecond_ / scale * 60.0 / tempo : 0.0;
    for (double division : kGridDivisions) {
        if (division * dpPerBeat >= kMinGridDp) return division;
    }
    const TimeSignature ts = project_.timeSignatureAt(std::max(0.0, beats));
    const double bar = ts.denominator > 0
                           ? static_cast<double>(ts.numerator) * 4.0 / ts.denominator
                           : 4.0;
    return bar > 0.0 ? bar : 4.0;
}

// Grid lines are counted from the current time signature's start so bars
// after an odd-length bar still land on bar lines.
double App::snap(double beats) const {
    const double clamped = std::max(0.0, beats);
    const double grid = gridBeatsAt(clamped);
    const auto& sigs = project_.timeSignatures();
    double origin = 0.0;
    double next = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < sigs.size(); ++i) {
        if (sigs[i].positionBeats <= clamped + 1e-9) {
            origin = std::max(0.0, sigs[i].positionBeats);
            next = i + 1 < sigs.size() ? sigs[i + 1].positionBeats
                                       : std::numeric_limits<double>::infinity();
        }
    }
    const double snapped = origin + std::round((clamped - origin) / grid) * grid;
    return std::min(snapped, next);
}

void App::applyTempoFromUi() {
    if (!tempoInput_) return;

    double bpm = 0.0;
    try {
        bpm = std::stod(tempoInput_->GetValue());
    } catch (...) {
        syncTempoControl();
        return;
    }
    bpm = std::clamp(bpm, 1.0, 999.0);

    const double position = std::max(0.0, project_.transport().positionBeats.load());
    if (std::fabs(project_.tempoAt(position) - bpm) > 1e-6) {
        undo_.perform(std::make_unique<SetTempoCommand>(position, bpm));
    }
    syncTempoControl();
}

void App::syncTempoControl() {
    if (!tempoInput_) return;
    // Don't clobber the field while the user is typing in it.
    if (context_ && context_->GetFocusElement() == static_cast<Rml::Element*>(tempoInput_)) return;

    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g",
                  project_.tempoAt(project_.transport().positionBeats.load()));
    if (tempoInput_->GetValue() != buffer) tempoInput_->SetValue(buffer);
}

void App::syncTrackHeaders() {
    if (dragMode_ == DragMode::Fader) return;

    const double beat = project_.transport().positionBeats.load();
    for (const FaderRef& ref : faderRefs_) {
        const Track* track = project_.findTrack(ref.track);
        if (!track) continue;
        const Param* param = project_.params().find(track->volumeParam);
        if (!param) continue;
        float volume = param->value;
        const bool volumeAutomated = automatedValue(*track, track->volumeParam, beat, volume);
        const float range = param->range.max - param->range.min;
        const float ratio =
            range > 0.0f ? std::clamp((volume - param->range.min) / range, 0.0f, 1.0f) : 0.0f;
        ref.fill->SetProperty("width", std::to_string(static_cast<int>(ratio * 100.0f)) + "%");
        if (Rml::Element* fader = ref.fill->GetParentNode()) {
            fader->SetClass("automated", volumeAutomated);
        }

        float pan = project_.params().value(track->panParam);
        const bool panAutomated = automatedValue(*track, track->panParam, beat, pan);
        setPanFill(ref.panFill, pan);
        if (ref.panFill) {
            if (Rml::Element* panEl = ref.panFill->GetParentNode()) {
                panEl->SetClass("automated", panAutomated);
            }
        }
    }
}

std::vector<std::pair<double, int>> App::collectBarMarks(double fromBeat, double toBeat) const {
    std::vector<std::pair<double, int>> marks;
    if (toBeat <= fromBeat) return marks;

    const auto& signatures = project_.timeSignatures();
    int barNumber = 0;

    // Lay bars out segment by segment: each time signature defines a bar length
    // of numerator * 4 / denominator quarter-note beats, starting at its change.
    // Numbering always starts at beat 0 so the markers match the timeline ruler.
    for (std::size_t i = 0; i < signatures.size(); ++i) {
        const double segmentStart = std::max(0.0, signatures[i].positionBeats);
        if (segmentStart > toBeat + 1e-6) break;
        const double nextStart =
            (i + 1 < signatures.size()) ? signatures[i + 1].positionBeats : toBeat + 1.0;

        const double barBeats = static_cast<double>(signatures[i].numerator) * 4.0 /
                                static_cast<double>(signatures[i].denominator);
        if (barBeats <= 0.0) continue;

        for (double beat = segmentStart; beat < nextStart - 1e-6 && beat <= toBeat + 1e-6;
             beat += barBeats) {
            if (beat >= fromBeat - 1e-6) marks.push_back({beat, barNumber});
            ++barNumber;
        }
    }
    return marks;
}

void App::buildRulerTicks() {
    Rml::Element* ticks = rulerTicks_ ? rulerTicks_ : ruler_;
    ticks->SetInnerRML("");

    std::vector<double> barPositions;
    for (const auto& mark : collectBarMarks(0.0, timelineBeats_)) {
        barPositions.push_back(mark.first);

        Rml::ElementPtr tick = document_->CreateElement("div");
        tick->SetClass("tick", true);
        tick->SetClass("bar", true);
        tick->SetProperty("left", px(beatToX(mark.first)));

        Rml::ElementPtr label = document_->CreateElement("div");
        label->SetClass("tick-label", true);
        label->SetInnerRML(std::to_string(mark.second));
        tick->AppendChild(std::move(label));

        ticks->AppendChild(std::move(tick));
    }

    for (int beat = 0; beat <= static_cast<int>(timelineBeats_); ++beat) {
        bool isBar = false;
        for (double bar : barPositions) {
            if (std::fabs(bar - beat) < 1e-6) {
                isBar = true;
                break;
            }
        }
        if (isBar) continue;

        Rml::ElementPtr tick = document_->CreateElement("div");
        tick->SetClass("tick", true);
        tick->SetProperty("left", px(beatToX(beat)));
        ticks->AppendChild(std::move(tick));
    }

    refreshTimelineWidth();
    updateLoopRegion();
}

void App::rebuildTimeline() {
    // Rebuilding drops the children and with them the scroll offset; keep the
    // vertical position stable across edits.
    const float scrollTop = rows_ ? rows_->GetScrollTop() : 0.0f;

    rows_->SetInnerRML("");
    laneElements_.clear();
    laneViewports_.clear();
    autoRowElements_.clear();
    recordingClipElement_ = nullptr;
    recordingAutoRow_ = nullptr;
    recordingAutoStrip_ = nullptr;
    recordingPitchDrawn_ = 0;
    recordingActiveElements_.clear();
    recordingWaveElements_.clear();
    recordingWaveDisplay_.clear();
    recordingWaveScale_ = 0.0f;
    audioRecordPreviews_.clear();
    faderRefs_.clear();
    highlightedLane_ = nullptr;
    masterLane_ = nullptr;
    selectedHeader_ = nullptr;
    dragElement_ = nullptr;
    dragLane_ = nullptr;

    {
        const Track& master = project_.master();
        Rml::ElementPtr header = buildTrackHeader(master, true);

        Rml::ElementPtr row = document_->CreateElement("div");
        row->SetClass("track-row", true);
        row->SetClass("master", true);
        row->AppendChild(std::move(header));

        Rml::ElementPtr lane = document_->CreateElement("div");
        lane->SetClass("lane", true);
        lane->SetClass("master", true);
        Rml::Element* laneViewportRaw = lane.get();

        Rml::ElementPtr laneContent = document_->CreateElement("div");
        laneContent->SetClass("lane-content", true);
        if (timelineContentWidth_ > 0.0) {
            laneContent->SetProperty("width", px(timelineContentWidth_));
        }
        lane->AppendChild(std::move(laneContent));
        appendAutomationRows(lane.get(), master);
        row->AppendChild(std::move(lane));
        rows_->AppendChild(std::move(row));
        // Deliberately not in laneElements_: those map 1:1 to project tracks for
        // clip dragging. The master lane only needs to scroll in lockstep.
        laneViewports_.push_back(laneViewportRaw);
        masterLane_ = laneViewportRaw;
    }

    for (const Track& track : project_.tracks()) {
        Rml::ElementPtr header = buildTrackHeader(track, false);

        Rml::ElementPtr row = document_->CreateElement("div");
        row->SetClass("track-row", true);
        row->AppendChild(std::move(header));

        Rml::ElementPtr lane = document_->CreateElement("div");
        lane->SetClass("lane", true);
        Rml::Element* laneViewportRaw = lane.get();

        Rml::ElementPtr laneContent = document_->CreateElement("div");
        laneContent->SetClass("lane-content", true);
        Rml::Element* laneRaw = laneContent.get();
        if (timelineContentWidth_ > 0.0) {
            laneRaw->SetProperty("width", px(timelineContentWidth_));
        }

        for (const Clip& clip : track.clips) {
            Rml::ElementPtr element = document_->CreateElement("div");
            element->SetClass("clip", true);
            if (clip.type == ClipType::Midi) {
                element->SetClass("midi", true);
            }
            if (isClipSelected(track.id, clip.id)) {
                element->SetClass("selected", true);
            }
            const TrackColorShade& shade = trackColorShade(track.color);
            element->SetProperty("--clip-bg", shade.base);
            element->SetProperty("--clip-border", shade.border);
            element->SetProperty("--clip-bg-hover", shade.hover);
            element->SetProperty("--clip-bg-selected", shade.selected);
            element->SetProperty("--clip-text", shade.text);
            element->SetId(makeClipId(track.id, clip.id));
            element->SetProperty("left", px(beatToX(clip.startBeats)));
            element->SetProperty(
                "width", px(beatToX(clip.startBeats + clip.lengthBeats) - beatToX(clip.startBeats)));
            element->AddEventListener("mousedown", this);
            if (clip.type == ClipType::Midi) {
                element->AddEventListener("dblclick", this);
            }

            Rml::Element* clipRaw = element.get();
            Rml::ElementPtr content = document_->CreateElement("div");
            content->SetClass("clip-content", true);
            buildClipContent(content.get(), clip);
            clipRaw->AppendChild(std::move(content));

            Rml::ElementPtr label = document_->CreateElement("span");
            label->SetClass("clip-label", true);
            label->SetInnerRML(clip.name);
            clipRaw->AppendChild(std::move(label));

            Rml::ElementPtr left = document_->CreateElement("div");
            left->SetClass("clip-handle", true);
            left->SetClass("left", true);
            left->SetId("clipl:" + std::to_string(track.id) + ":" + std::to_string(clip.id));
            left->AddEventListener("mousedown", this);
            clipRaw->AppendChild(std::move(left));

            Rml::ElementPtr right = document_->CreateElement("div");
            right->SetClass("clip-handle", true);
            right->SetClass("right", true);
            right->SetId("clipr:" + std::to_string(track.id) + ":" + std::to_string(clip.id));
            right->AddEventListener("mousedown", this);
            clipRaw->AppendChild(std::move(right));

            laneRaw->AppendChild(std::move(element));
        }

        lane->AppendChild(std::move(laneContent));
        appendAutomationRows(lane.get(), track);
        row->AppendChild(std::move(lane));
        rows_->AppendChild(std::move(row));
        laneElements_.push_back(laneRaw);
        laneViewports_.push_back(laneViewportRaw);
    }

    Rml::ElementPtr addTrack = document_->CreateElement("div");
    addTrack->SetClass("add-track-row", true);
    addTrack->SetId("newtrack");
    addTrack->SetInnerRML("+ New Track");
    addTrack->AddEventListener("mousedown", this);
    rows_->AppendChild(std::move(addTrack));

    if (recording_) ensureRecordingPreview();
    applyTimelineScroll();
    refreshTimelineWidth();
    if (rows_) rows_->SetScrollTop(scrollTop);

    // Keep a valid track selected: if the current selection no longer exists
    // (deleted track, new/cleared project, undo), fall back to the first track.
    if (selectedTrack_ != 0 && !project_.findTrack(selectedTrack_)) {
        selectedTrack_ = project_.tracks().empty() ? 0 : project_.tracks().front().id;
        selectedClip_ = 0;
        selectedClips_.clear();
    }
    if (selectedTrack_ == 0 && !project_.tracks().empty()) {
        selectedTrack_ = project_.tracks().front().id;
    }
    if (selectedTrack_ != 0) {
        selectedHeader_ = document_->GetElementById(makeTrackId(selectedTrack_));
        if (selectedHeader_) selectedHeader_->SetClass("selected", true);
    }

    lastRevision_ = project_.revision();
}

Rml::ElementPtr App::buildTrackHeader(const Track& track, bool is_master) {
    Rml::ElementPtr header = document_->CreateElement("div");
    header->SetClass("track-header", true);
    if (is_master) header->SetClass("master", true);
    header->SetId(makeTrackId(track.id));
    if (track.id == selectedTrack_) {
        header->SetClass("selected", true);
        selectedHeader_ = header.get();
    }
    header->AddEventListener("mousedown", this);

    if (!is_master) {
        Rml::ElementPtr color = document_->CreateElement("div");
        color->SetClass("track-color", true);
        color->SetId("trackcolor:" + std::to_string(track.id));
        const TrackColorShade& shade = trackColorShade(track.color);
        color->SetProperty("background", shade.base);
        color->SetProperty("border-color", shade.border);
        color->AddEventListener("mousedown", this);
        header->AppendChild(std::move(color));
    }

    Rml::ElementPtr top = document_->CreateElement("div");
    top->SetClass("track-top", true);

    if (!is_master) {
        Rml::ElementPtr record = document_->CreateElement("span");
        record->SetClass("rec-btn", true);
        record->SetId("record:" + std::to_string(track.id));
        if (recording_ && recordingTrack_ == track.id) record->SetClass("active", true);
        record->SetInnerRML("REC");
        record->AddEventListener("mousedown", this);
        top->AppendChild(std::move(record));
    }

    Rml::ElementPtr name = document_->CreateElement("input");
    name->SetClass("track-name", true);
    name->SetAttribute("type", "text");
    name->SetId("trackname:" + std::to_string(track.id));
    if (Rml::ElementFormControl* control =
            rmlui_dynamic_cast<Rml::ElementFormControl*>(name.get())) {
        control->SetValue(track.name);
    }
    name->AddEventListener("change", this);
    top->AppendChild(std::move(name));

    Rml::ElementPtr mute = document_->CreateElement("span");
    mute->SetClass("ms-btn", true);
    mute->SetClass("mute", true);
    mute->SetId("mute:" + std::to_string(track.id));
    mute->SetInnerRML("M");
    if (project_.params().value(track.muteParam) > 0.5f) mute->SetClass("active", true);
    mute->AddEventListener("mousedown", this);
    top->AppendChild(std::move(mute));

    if (!is_master) {
        Rml::ElementPtr solo = document_->CreateElement("span");
        solo->SetClass("ms-btn", true);
        solo->SetClass("solo", true);
        solo->SetId("solo:" + std::to_string(track.id));
        solo->SetInnerRML("S");
        if (project_.params().value(track.soloParam) > 0.5f) solo->SetClass("active", true);
        solo->AddEventListener("mousedown", this);
        top->AppendChild(std::move(solo));
    }

    header->AppendChild(std::move(top));

    Rml::ElementPtr controls = document_->CreateElement("div");
    controls->SetClass("track-controls", true);

    Rml::ElementPtr fader = document_->CreateElement("div");
    fader->SetClass("fader", true);
    fader->SetId(makeFaderId(track.id));
    Rml::ElementPtr fill = document_->CreateElement("div");
    fill->SetClass("fader-fill", true);
    Rml::Element* fillRaw = fill.get();
    fader->AppendChild(std::move(fill));
    fader->AddEventListener("mousedown", this);
    controls->AppendChild(std::move(fader));

    Rml::ElementPtr pan = document_->CreateElement("div");
    pan->SetClass("pan", true);
    pan->SetId("pan:" + std::to_string(track.id));
    pan->SetAttribute("title", "Pan (double-click to centre)");
    Rml::ElementPtr panCenter = document_->CreateElement("div");
    panCenter->SetClass("pan-center", true);
    pan->AppendChild(std::move(panCenter));
    Rml::ElementPtr panFill = document_->CreateElement("div");
    panFill->SetClass("pan-fill", true);
    Rml::Element* panFillRaw = panFill.get();
    pan->AppendChild(std::move(panFill));
    pan->AddEventListener("mousedown", this);
    pan->AddEventListener("dblclick", this);
    controls->AppendChild(std::move(pan));
    header->AppendChild(std::move(controls));

    faderRefs_.push_back(FaderRef{track.id, fillRaw, panFillRaw});

    if (!is_master) {
        Rml::ElementPtr source = document_->CreateElement("div");
        source->SetClass("slot-row", true);
        source->SetClass("source-row", true);
        source->SetId("source:" + std::to_string(track.id));
        if (track.instrument && !project_.pluginEnabled(*track.instrument)) {
            source->SetClass("disabled", true);
        }
        Rml::ElementPtr sourceLabelEl = document_->CreateElement("span");
        sourceLabelEl->SetClass("slot-label", true);
        const std::string sourceLabel =
            track.instrument ? ("<span class=\"slot-tag\">INST</span> " + track.instrument->name)
                             : "<span class=\"slot-tag\">SRC</span> Audio (clips)";
        sourceLabelEl->SetInnerRML(sourceLabel);
        source->AppendChild(std::move(sourceLabelEl));
        source->AddEventListener("mousedown", this);
        if (track.instrument && engine_.pluginHasEditor(track.instrument->id)) {
            Rml::ElementPtr open = document_->CreateElement("span");
            open->SetClass("slot-open", true);
            open->SetId("editinst:" + std::to_string(track.id));
            open->SetInnerRML("open");
            open->AddEventListener("mousedown", this);
            source->AppendChild(std::move(open));
        }
        header->AppendChild(std::move(source));
    }

    for (const PluginSlot& slot : track.inserts) {
        Rml::ElementPtr insert = document_->CreateElement("div");
        insert->SetClass("slot-row", true);
        insert->SetClass("insert-row", true);
        insert->SetId(makeInsertId(track.id, slot.id));
        if (!project_.pluginEnabled(slot)) insert->SetClass("disabled", true);
        Rml::ElementPtr insertLabel = document_->CreateElement("span");
        insertLabel->SetClass("slot-label", true);
        insertLabel->SetInnerRML("<span class=\"slot-tag\">FX</span> " + slot.name);
        insert->AppendChild(std::move(insertLabel));
        insert->AddEventListener("mousedown", this);

        if (engine_.pluginHasEditor(slot.id)) {
            Rml::ElementPtr open = document_->CreateElement("span");
            open->SetClass("slot-open", true);
            open->SetId("editplugin:" + std::to_string(track.id) + ":" + std::to_string(slot.id));
            open->SetInnerRML("open");
            open->AddEventListener("mousedown", this);
            insert->AppendChild(std::move(open));
        }

        header->AppendChild(std::move(insert));
    }

    Rml::ElementPtr add = document_->CreateElement("div");
    add->SetClass("slot-row", true);
    add->SetClass("add-plugin-row", true);
    add->SetId("addplugin:" + std::to_string(track.id));
    add->SetInnerRML("+ Add plugin");
    add->AddEventListener("mousedown", this);
    header->AppendChild(std::move(add));

    Rml::ElementPtr addAuto = document_->CreateElement("div");
    addAuto->SetClass("slot-row", true);
    addAuto->SetClass("add-automation-row", true);
    addAuto->SetId("addauto:" + std::to_string(track.id));
    addAuto->SetInnerRML("+ Automation");
    addAuto->AddEventListener("mousedown", this);
    header->AppendChild(std::move(addAuto));

    return header;
}

bool App::isEditingTrackName() const {
    if (!context_) return false;
    Rml::Element* focused = context_->GetFocusElement();
    return focused && focused->GetId().rfind("trackname:", 0) == 0;
}

void App::updatePlayhead() {
    if (!ruler_ || !playhead_ || !playheadClip_) return;
    // Park the playhead at the record start while the count-in rolls back, so
    // it does not jump backwards a measure before capture begins.
    const double position =
        countInActive_ ? countInEndBeat_ : project_.transport().positionBeats.load();
    // Offset relative to the clipped lane region so the playhead cannot slide
    // over the track headers when the timeline is scrolled left.
    const float offset = ruler_->GetAbsoluteLeft() - playheadClip_->GetAbsoluteLeft();
    const float left = offset + static_cast<float>(beatToX(position));
    // Cull explicitly as well as relying on the clip: when the playhead's beat
    // has scrolled off the left of the lane it would otherwise sit over the
    // track headers.
    playhead_->SetProperty("visibility", left >= 0.0f ? "visible" : "hidden");
    if (left != lastPlayheadLeft_) {
        lastPlayheadLeft_ = left;
        playhead_->SetProperty("left", std::to_string(static_cast<int>(left)) + "px");
    }
}

void App::applyTimelineScroll() {
    const float scroll = static_cast<float>(timelineScrollX_);
    if (rulerClip_) rulerClip_->SetScrollLeft(scroll);
    for (Rml::Element* lane : laneViewports_) lane->SetScrollLeft(scroll);
    updateTimelineScrollbar();
}

double App::maxTimelineScroll() const {
    const double viewport = rulerClip_ ? rulerClip_->GetClientWidth() : 0.0;
    return std::max(0.0, timelineContentWidth_ - viewport);
}

void App::scrollTimelineBy(double delta) {
    const double next = std::clamp(timelineScrollX_ + delta, 0.0, maxTimelineScroll());
    if (next != timelineScrollX_) {
        timelineScrollX_ = next;
        applyTimelineScroll();
    }
}

namespace {

// The cursor's offset within the visible viewport, which stays put during a zoom.
double zoomAnchorInViewport(Rml::Element* viewport, double client_x) {
    if (!viewport) return 0.0;
    const double left = viewport->GetAbsoluteLeft() + viewport->GetClientLeft();
    return std::clamp(client_x - left, 0.0, static_cast<double>(viewport->GetClientWidth()));
}

// Scroll offset that keeps the content under the anchor fixed. Horizontal
// position is linear in the zoom scale for all three views, including the
// timeline under tempo changes (it is linear in seconds).
double scrollAfterZoom(double scroll, double anchor, double oldScale, double newScale) {
    return std::max(0.0, (scroll + anchor) / oldScale * newScale - anchor);
}

}  // namespace

void App::zoomTimeline(double factor, double anchor_client_x) {
    const double oldScale = pixelsPerSecond_;
    const double newScale =
        std::clamp(oldScale * factor, 8.0 * uiScale_, 2000.0 * uiScale_);
    if (std::fabs(newScale - oldScale) < 1e-9) return;

    const double anchor = zoomAnchorInViewport(rulerClip_, anchor_client_x);
    pixelsPerSecond_ = newScale;
    timelineScrollX_ = scrollAfterZoom(timelineScrollX_, anchor, oldScale, newScale);

    refreshTimelineWidth();
    rebuildTimeline();
    buildRulerTicks();
}

void App::zoomPianoRoll(double factor, double anchor_client_x) {
    if (!prGrid_) return;
    const double oldScale = prPixelsPerBeat_;
    const double newScale =
        std::clamp(oldScale * factor, 20.0 * uiScale_, 2000.0 * uiScale_);
    if (std::fabs(newScale - oldScale) < 1e-9) return;

    // Several wheel events can arrive before layout runs, so continue from any
    // scroll that is still waiting to be applied.
    const double scroll = prPendingScrollLeft_ >= 0.0 ? prPendingScrollLeft_
                          : prScroll_                 ? prScroll_->GetScrollLeft()
                                                      : 0.0;
    const double anchor = zoomAnchorInViewport(prScroll_, anchor_client_x);

    prPixelsPerBeat_ = newScale;
    layoutPianoRoll();
    prPendingScrollLeft_ = scrollAfterZoom(scroll, anchor, oldScale, newScale);
}

void App::zoomAutomationEditor(double factor, double anchor_client_x) {
    if (autoEditClip_ == 0 || !autoEditorGrid_) return;
    const double oldScale = autoEditPxPerBeat_;
    const double newScale =
        std::clamp(oldScale * factor, 20.0 * uiScale_, 2000.0 * uiScale_);
    if (std::fabs(newScale - oldScale) < 1e-9) return;

    const double scroll = aePendingScrollLeft_ >= 0.0 ? aePendingScrollLeft_
                          : autoEditorScroll_         ? autoEditorScroll_->GetScrollLeft()
                                                      : 0.0;
    const double anchor = zoomAnchorInViewport(autoEditorScroll_, anchor_client_x);

    autoEditPxPerBeat_ = newScale;
    buildAutomationEditor();
    aePendingScrollLeft_ = scrollAfterZoom(scroll, anchor, oldScale, newScale);
}

void App::applyPinchZoom() {
    const double factor = takePinchZoomFactor();
    // A timeline zoom rebuilds the elements that an in-progress drag is holding.
    if (factor == 1.0 || !context_ || dragMode_ != DragMode::None) return;

    GLFWwindow* window = glfwGetCurrentContext();
    if (!window) return;
    int windowWidth = 0;
    int framebufferWidth = 0;
    glfwGetWindowSize(window, &windowWidth, nullptr);
    glfwGetFramebufferSize(window, &framebufferWidth, nullptr);
    if (windowWidth <= 0) return;
    double cursorX = 0.0;
    glfwGetCursorPos(window, &cursorX, nullptr);
    // Same conversion the backend applies to mouse events.
    const double mouseX = cursorX * framebufferWidth / windowWidth;

    for (Rml::Element* element = context_->GetHoverElement(); element;
         element = element->GetParentNode()) {
        if (element == autoEditorScroll_ || element == autoEditorRuler_) {
            zoomAutomationEditor(factor, mouseX);
            return;
        }
        if (element == prScroll_ || element == prKeys_ || element == prRuler_) {
            zoomPianoRoll(factor, mouseX);
            return;
        }
        if (element == timeline_) {
            zoomTimeline(factor, mouseX);
            return;
        }
    }
}

void App::refreshTimelineWidth() {
    double viewport = rulerClip_ ? rulerClip_->GetClientWidth() : 0.0;
    if (viewport <= 0.0 && timeline_) {
        viewport = std::max(0.0, timeline_->GetClientWidth() - 200.0 * uiScale_);
    }
    timelineContentWidth_ = std::max(beatToX(timelineBeats_), viewport);
    if (ruler_) ruler_->SetProperty("width", px(timelineContentWidth_));
    for (Rml::Element* lane : laneElements_) {
        lane->SetProperty("width", px(timelineContentWidth_));
    }
    for (Rml::Element* row : autoRowElements_) {
        row->SetProperty("width", px(timelineContentWidth_));
    }
    timelineScrollX_ = std::clamp(timelineScrollX_, 0.0, maxTimelineScroll());
    applyTimelineScroll();
}

void App::updateTimelineExtent() {
    double maxEnd = 0.0;
    for (const Track* trackPtr : timelineTracks()) {
        const Track& track = *trackPtr;
        for (const Clip& clip : track.clips) {
            maxEnd = std::max(maxEnd, clip.startBeats + clip.lengthBeats);
        }
        for (const AutomationClip& lane : track.automation) {
            maxEnd = std::max(maxEnd, lane.startBeats + lane.lengthBeats);
        }
    }
    if (recording_) {
        maxEnd = std::max(maxEnd, project_.transport().positionBeats.load());
    }
    // The default loop from the L key can run past the current end of the timeline.
    maxEnd = std::max(maxEnd, project_.transport().loopEndBeats.load());

    const double needed = std::ceil(std::max(32.0, maxEnd + 8.0) / 4.0) * 4.0;
    if (std::fabs(needed - timelineBeats_) > 1e-6) {
        timelineBeats_ = needed;
        buildRulerTicks();
        refreshTimelineWidth();
    }
}

void App::followPlayhead() {
    if (!rulerClip_) return;
    const double viewport = rulerClip_->GetClientWidth();
    if (viewport <= 0.0) return;

    const double position = beatToX(project_.transport().positionBeats.load());
    const double margin = 60.0 * uiScale_;
    double next = timelineScrollX_;
    if (position - timelineScrollX_ > viewport - margin) {
        next = position - viewport + margin;
    } else if (position < timelineScrollX_) {
        next = position;
    } else {
        return;
    }

    next = std::clamp(next, 0.0, maxTimelineScroll());
    if (next != timelineScrollX_) {
        timelineScrollX_ = next;
        applyTimelineScroll();
    }
}

void App::updateTimelineScrollbar() {
    if (!timelineHScroll_ || !timelineThumb_) return;

    const double viewport = rulerClip_ ? rulerClip_->GetClientWidth() : 0.0;
    const double track = timelineHScroll_->GetClientWidth();
    if (track <= 0.0 || timelineContentWidth_ <= viewport + 0.5) {
        timelineHScroll_->SetClass("hidden", true);
        return;
    }

    timelineHScroll_->SetClass("hidden", false);
    const double thumbWidth =
        std::max(28.0 * uiScale_, track * viewport / timelineContentWidth_);
    const double range = std::max(1.0, track - thumbWidth);
    const double maxScroll = maxTimelineScroll();
    const double left = maxScroll > 0.0 ? (timelineScrollX_ / maxScroll) * range : 0.0;
    timelineThumb_->SetProperty("width", px(thumbWidth));
    timelineThumb_->SetProperty("left", px(left));
}

void App::beginTimelineScrollDrag(float mouse_x) {
    dragMode_ = DragMode::TimelineScroll;
    timelineScrollGrabX_ = mouse_x;
    timelineScrollAtGrab_ = timelineScrollX_;
}

void App::updateTimelineScrollDrag(float mouse_x) {
    if (!timelineHScroll_ || !timelineThumb_) return;
    const double track = timelineHScroll_->GetClientWidth();
    const double thumbWidth = timelineThumb_->GetClientWidth();
    const double range = std::max(1.0, track - thumbWidth);
    const double maxScroll = maxTimelineScroll();
    const double delta = (mouse_x - timelineScrollGrabX_) * (maxScroll / range);
    timelineScrollX_ = std::clamp(timelineScrollAtGrab_ + delta, 0.0, maxScroll);
    applyTimelineScroll();
}

void App::beginSeek(float mouse_x, bool snapToGrid) {
    const double left = ruler_->GetAbsoluteLeft();
    double beat = std::clamp(xToBeat(mouse_x - left), 0.0, timelineBeats_);
    if (snapToGrid) beat = std::clamp(snap(beat), 0.0, timelineBeats_);
    project_.transport().positionBeats.store(beat);
    dragMode_ = DragMode::Seek;
    lastPlayheadLeft_ = -1.0f;
}

void App::beginLoopDrag(float mouse_x, bool snapToGrid) {
    const double left = ruler_->GetAbsoluteLeft();
    double beat = std::clamp(xToBeat(mouse_x - left), 0.0, timelineBeats_);
    if (snapToGrid) beat = std::clamp(snap(beat), 0.0, timelineBeats_);
    loopDragAnchorBeats_ = beat;
    loopDragAnchorX_ = mouse_x;
    loopDragSnap_ = snapToGrid;
    loopDragMoved_ = false;
    dragMode_ = DragMode::Loop;
}

void App::updateLoopDrag(float mouse_x) {
    // Ignore the jitter of a plain click; only a real drag draws a loop.
    if (!loopDragMoved_ && std::fabs(mouse_x - loopDragAnchorX_) < 3.0f) return;
    loopDragMoved_ = true;

    const double left = ruler_->GetAbsoluteLeft();
    double beat = std::clamp(xToBeat(mouse_x - left), 0.0, timelineBeats_);
    if (loopDragSnap_) beat = std::clamp(snap(beat), 0.0, timelineBeats_);

    const double start = std::min(loopDragAnchorBeats_, beat);
    const double end = std::max(loopDragAnchorBeats_, beat);
    if (end - start <= 1e-6) return;

    Transport& transport = project_.transport();
    transport.loopStartBeats.store(start);
    transport.loopEndBeats.store(end);
    transport.loopEnabled.store(true);
    updateLoopRegion();
}

void App::endLoopDrag() {
    // A press with no drag is a seek, exactly as before.
    if (!loopDragMoved_) beginSeek(loopDragAnchorX_, loopDragSnap_);
    dragMode_ = DragMode::None;
    loopDragMoved_ = false;
}

void App::updateLoopRegion() {
    if (!loopOverlay_ || !ruler_ || !playheadClip_) return;
    const Transport& transport = project_.transport();
    const double start = transport.loopStartBeats.load();
    const double end = transport.loopEndBeats.load();
    if (!transport.loopEnabled.load() || end - start <= 1e-6) {
        loopOverlay_->SetClass("hidden", true);
        if (loopBar_) loopBar_->SetClass("hidden", true);
        return;
    }
    const double width = std::max(1.0, beatToX(end) - beatToX(start));

    // Mirror the playhead's offset math so both overlays scroll with the ruler.
    const double offset = ruler_->GetAbsoluteLeft() - playheadClip_->GetAbsoluteLeft();
    loopOverlay_->SetClass("hidden", false);
    loopOverlay_->SetProperty("left", px(offset + beatToX(start)));
    loopOverlay_->SetProperty("width", px(width));

    // The measure-bar highlight shares the same scroll offset; its height comes
    // from CSS so it covers just the ruler row.
    if (loopBar_) {
        loopBar_->SetClass("hidden", false);
        loopBar_->SetProperty("left", px(offset + beatToX(start)));
        loopBar_->SetProperty("width", px(width));
    }
}

void App::updateEditorPlayheads() {
    const double position =
        countInActive_ ? countInEndBeat_ : project_.transport().positionBeats.load();

    if (prPlayhead_) {
        const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
        const bool visible =
            clip && position >= clip->startBeats - 1e-9 &&
            position <= clip->startBeats + prTotalBeats_ + 1e-9;
        const float left =
            visible ? static_cast<float>((position - clip->startBeats) * prPixelsPerBeat_) : -1.0f;
        if (visible != prPlayheadVisible_) {
            prPlayheadVisible_ = visible;
            prPlayhead_->SetClass("hidden", !visible);
            lastPrPlayheadLeft_ = -1.0f;
        }
        if (visible && left != lastPrPlayheadLeft_) {
            lastPrPlayheadLeft_ = left;
            prPlayhead_->SetProperty("left", std::to_string(static_cast<int>(left)) + "px");
        }
    }

    if (autoEditorPlayhead_) {
        const AutomationClip* clip = project_.findAutomationClip(autoEditTrack_, autoEditClip_);
        const bool visible =
            clip && position >= clip->startBeats - 1e-9 &&
            position <= clip->startBeats + clip->lengthBeats + 1e-9;
        const float left =
            visible ? static_cast<float>((position - clip->startBeats) * autoEditPxPerBeat_) : -1.0f;
        if (visible != aePlayheadVisible_) {
            aePlayheadVisible_ = visible;
            autoEditorPlayhead_->SetClass("hidden", !visible);
            lastAePlayheadLeft_ = -1.0f;
        }
        if (visible && left != lastAePlayheadLeft_) {
            lastAePlayheadLeft_ = left;
            autoEditorPlayhead_->SetProperty("left", std::to_string(static_cast<int>(left)) + "px");
        }
    }
}

void App::beginEditorSeek(float mouse_x, bool automation) {
    editorSeekAuto_ = automation;
    updateEditorSeek(mouse_x);
    dragMode_ = DragMode::EditorSeek;
}

void App::updateEditorSeek(float mouse_x) {
    if (editorSeekAuto_) {
        if (!autoEditorGrid_ || autoEditClip_ == 0) return;
        const AutomationClip* clip = project_.findAutomationClip(autoEditTrack_, autoEditClip_);
        if (!clip || autoEditPxPerBeat_ <= 0.0) return;
        const double local =
            (mouse_x - autoEditorGrid_->GetAbsoluteLeft()) / autoEditPxPerBeat_;
        project_.transport().positionBeats.store(
            clip->startBeats + std::clamp(local, 0.0, std::max(0.0, clip->lengthBeats)));
        return;
    }

    if (!prGrid_ || pianoClip_ == 0 || prPixelsPerBeat_ <= 0.0) return;
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) return;
    const double local = (mouse_x - prGrid_->GetAbsoluteLeft()) / prPixelsPerBeat_;
    project_.transport().positionBeats.store(
        clip->startBeats + std::clamp(local, 0.0, prTotalBeats_));
}

void App::clearLoop() {
    Transport& transport = project_.transport();
    transport.loopEnabled.store(false);
    transport.loopStartBeats.store(0.0);
    transport.loopEndBeats.store(0.0);
    updateLoopRegion();
}

void App::beginClipDrag(Rml::Element* element, float mouse_x, bool additive) {
    TrackId trackId = 0;
    ClipId clipId = 0;
    if (!parseClipId(element->GetId(), trackId, clipId)) return;

    const Clip* clip = project_.findClip(trackId, clipId);
    if (!clip) return;

    const bool clickedSelected = isClipSelected(trackId, clipId);
    dragCollapseOnClick_ = false;
    dragMoved_ = false;
    if (additive) {
        if (selectedClips_.empty() && selectedClip_ != 0) selectedClips_.insert(selectedClip_);
        selectedClips_.insert(clipId);
        selectedClip_ = 0;
    } else if (clickedSelected) {
        // Keep the existing selection so it can be dragged as a group; collapse
        // to just this clip if the mouse is released without moving.
        dragCollapseOnClick_ = true;
        selectedTrack_ = trackId;
    } else {
        selectedClips_.clear();
        selectedAutoClips_.clear();
        selectedTrack_ = trackId;
        selectedClip_ = clipId;
    }
    refreshClipSelection();

    dragMode_ = DragMode::Clip;
    dragTrack_ = trackId;
    dragClip_ = clipId;
    dragElement_ = element;
    dragLane_ = element->GetParentNode();
    dragOriginalStart_ = clip->startBeats;
    dragPendingStart_ = clip->startBeats;
    dragTargetTrack_ = trackId;
    dragToNewTrack_ = false;
    dragGrabBeats_ = xToBeat(mouse_x - element->GetAbsoluteLeft());

    buildDragGroup(clip->startBeats);
}

void App::buildDragGroup(double draggedStart) {
    dragGroup_ = false;
    dragGroupClips_.clear();
    dragGroupAutos_.clear();
    dragGroupMinStart_ = draggedStart;

    const std::set<ClipId> clipSelection = currentClipSelection();
    if (clipSelection.size() + selectedAutoClips_.size() <= 1) return;

    dragGroup_ = true;
    for (const Track* trackPtr : timelineTracks()) {
        const Track& track = *trackPtr;
        for (const Clip& c : track.clips) {
            if (clipSelection.count(c.id) == 0) continue;
            Rml::Element* el = document_->GetElementById(makeClipId(track.id, c.id));
            dragGroupClips_.push_back({track.id, c.id, c.startBeats, el});
            dragGroupMinStart_ = std::min(dragGroupMinStart_, c.startBeats);
        }
        for (const AutomationClip& ac : track.automation) {
            if (selectedAutoClips_.count(ac.id) == 0) continue;
            Rml::Element* el = document_->GetElementById(makeAutomationId(track.id, ac.id));
            dragGroupAutos_.push_back({track.id, ac.id, ac.startBeats, el});
            dragGroupMinStart_ = std::min(dragGroupMinStart_, ac.startBeats);
        }
    }
}

void App::commitDragGroup(double delta) {
    if (delta == 0.0) return;
    auto compound = std::make_unique<CompoundCommand>("Move selection");
    for (const DragClipRef& ref : dragGroupClips_) {
        compound->add(
            std::make_unique<MoveClipCommand>(ref.clip, ref.track, ref.originalStart + delta));
    }
    for (const DragAutoRef& ref : dragGroupAutos_) {
        const AutomationClip* current = project_.findAutomationClip(ref.track, ref.clip);
        if (!current) continue;
        AutomationClip updated = *current;
        updated.startBeats = ref.originalStart + delta;
        for (AutomationPoint& point : updated.points) point.beat += delta;
        compound->add(
            std::make_unique<SetAutomationClipCommand>(ref.track, updated, "Move automation"));
    }
    undo_.perform(std::move(compound));
}

void App::beginWindowDrag(Rml::Element* header, float mouse_x, float mouse_y) {
    if (!header) return;
    Rml::Element* window = header->GetParentNode();
    if (!window) return;
    Rml::Element* parent = window->GetParentNode();
    const double parentLeft = parent ? parent->GetAbsoluteLeft() : 0.0;
    const double parentTop = parent ? parent->GetAbsoluteTop() : 0.0;

    windowDragElement_ = window;
    windowDragGrabX_ = mouse_x;
    windowDragGrabY_ = mouse_y;
    windowDragStartLeft_ = window->GetAbsoluteLeft() - parentLeft;
    windowDragStartTop_ = window->GetAbsoluteTop() - parentTop;
    // Drop the centering margin so `left` becomes an absolute position.
    window->SetProperty("margin-left", "0");
    dragMode_ = DragMode::WindowMove;
}

void App::updateWindowDrag(float mouse_x, float mouse_y) {
    if (dragMode_ != DragMode::WindowMove || !windowDragElement_) return;
    const double left = windowDragStartLeft_ + (mouse_x - windowDragGrabX_);
    const double top = std::max(0.0, windowDragStartTop_ + (mouse_y - windowDragGrabY_));
    windowDragElement_->SetProperty("left", px(left));
    windowDragElement_->SetProperty("top", px(top));
}

void App::endWindowDrag() {
    windowDragElement_ = nullptr;
    dragMode_ = DragMode::None;
}

void App::beginFaderDrag(Rml::Element* element, float mouse_x) {
    TrackId trackId = 0;
    const bool isPan = element->GetId().rfind("pan:", 0) == 0;
    if (isPan) {
        try {
            trackId = std::stoull(element->GetId().substr(4));
        } catch (...) {
            return;
        }
    } else if (!parseFaderId(element->GetId(), trackId)) {
        return;
    }

    const Track* track = project_.findTrack(trackId);
    if (!track) return;
    const ParamId paramId = isPan ? track->panParam : track->volumeParam;
    const Param* param = project_.params().find(paramId);
    if (!param) return;
    float automated = 0.0f;
    if (automatedValue(*track, paramId, project_.transport().positionBeats.load(), automated)) {
        showToast(isPan ? "Pan is automated here" : "Volume is automated here");
        return;
    }

    dragMode_ = DragMode::Fader;
    faderIsPan_ = isPan;
    faderTrack_ = trackId;
    faderParam_ = paramId;
    faderFill_ = isPan ? element->GetChild(1) : element->GetChild(0);
    faderMin_ = param->range.min;
    faderMax_ = param->range.max;
    faderOldValue_ = param->value;
    faderPendingValue_ = param->value;
    updateFader(mouse_x);
}

void App::updateFader(float mouse_x) {
    if (!faderFill_) return;
    Rml::Element* fader = faderFill_->GetParentNode();
    if (!fader) return;

    const float width = fader->GetClientWidth();
    if (width <= 0.0f) return;

    const float ratio =
        std::clamp(static_cast<float>((mouse_x - fader->GetAbsoluteLeft()) / width), 0.0f, 1.0f);
    faderPendingValue_ = faderMin_ + ratio * (faderMax_ - faderMin_);
    if (faderIsPan_) {
        // Snap near the middle so dragging back to centre is easy.
        if (std::fabs(faderPendingValue_) < 0.04f) faderPendingValue_ = 0.0f;
        setPanFill(faderFill_, faderPendingValue_);
    } else {
        faderFill_->SetProperty("width", std::to_string(static_cast<int>(ratio * 100.0f)) + "%");
    }
}

bool App::automatedValue(const Track& track, ParamId param, double beat, float& value) const {
    const AutomationClip* active = nullptr;
    for (const AutomationClip& lane : track.automation) {
        if (lane.target != AutomationTarget::Param || lane.param != param) continue;
        if (lane.points.empty()) continue;
        if (beat >= lane.startBeats - 1e-9 && beat <= lane.startBeats + lane.lengthBeats + 1e-9) {
            active = &lane;
        }
    }
    if (!active) return false;
    value = evaluateAutomation(active->points, beat, value);
    return true;
}

void App::setPanFill(Rml::Element* fill, float pan) {
    if (!fill) return;
    pan = std::clamp(pan, -1.0f, 1.0f);
    const float left = pan < 0.0f ? 50.0f + pan * 50.0f : 50.0f;
    fill->SetProperty("left", std::to_string(left) + "%");
    fill->SetProperty("width", std::to_string(std::fabs(pan) * 50.0f) + "%");
}

void App::updateDrag(float mouse_x, float mouse_y, bool snapToGrid) {
    if (dragMode_ == DragMode::Seek) {
        const double left = ruler_->GetAbsoluteLeft();
        double beat = std::clamp(xToBeat(mouse_x - left), 0.0, timelineBeats_);
        if (snapToGrid) beat = std::clamp(snap(beat), 0.0, timelineBeats_);
        project_.transport().positionBeats.store(beat);
        lastPlayheadLeft_ = -1.0f;
        return;
    }

    if (dragMode_ == DragMode::Fader) {
        updateFader(mouse_x);
        return;
    }

    if (dragMode_ != DragMode::Clip || !dragElement_) return;

    dragMoved_ = true;

    const double laneLeft = dragLane_ ? dragLane_->GetAbsoluteLeft() : 0.0;
    double beat = xToBeat(mouse_x - laneLeft) - dragGrabBeats_;
    beat = std::clamp(snapToGrid ? snap(beat) : beat, 0.0, timelineBeats_);
    dragPendingStart_ = beat;

    if (dragGroup_) {
        double delta = beat - dragOriginalStart_;
        if (dragGroupMinStart_ + delta < 0.0) delta = -dragGroupMinStart_;
        for (const DragClipRef& ref : dragGroupClips_) {
            if (ref.element)
                ref.element->SetProperty("left", px(beatToX(ref.originalStart + delta)));
        }
        for (const DragAutoRef& ref : dragGroupAutos_) {
            if (ref.element)
                ref.element->SetProperty("left", px(beatToX(ref.originalStart + delta)));
        }
        dragPendingStart_ = dragOriginalStart_ + delta;
        return;
    }

    dragElement_->SetProperty("left", px(beatToX(beat)));

    dragToNewTrack_ = false;
    dragTargetTrack_ = 0;
    int target = -1;
    for (int i = 0; i < static_cast<int>(laneElements_.size()); ++i) {
        const float top = laneElements_[i]->GetAbsoluteTop();
        const float height = laneElements_[i]->GetClientHeight();
        if (mouse_y >= top && mouse_y < top + height) {
            target = i;
            break;
        }
    }

    bool overMaster = false;
    if (masterLane_) {
        const float masterTop = masterLane_->GetAbsoluteTop();
        overMaster = mouse_y >= masterTop &&
                     mouse_y < masterTop + masterLane_->GetClientHeight();
    }

    if (target >= 0 && target < static_cast<int>(project_.tracks().size())) {
        dragTargetTrack_ = project_.tracks()[target].id;
    } else if (!laneElements_.empty() && !overMaster) {
        const float lastBottom =
            laneElements_.back()->GetAbsoluteTop() + laneElements_.back()->GetClientHeight();
        if (mouse_y >= lastBottom) {
            dragToNewTrack_ = true;
        } else if (!project_.tracks().empty()) {
            dragTargetTrack_ = project_.tracks().front().id;
        }
    }

    for (Rml::Element* lane : laneElements_) {
        lane->SetClass("drop", false);
    }
    if (target >= 0 && target < static_cast<int>(laneElements_.size())) {
        laneElements_[target]->SetClass("drop", true);
    }
    rows_->SetClass("new-track", dragToNewTrack_);
}

void App::endDrag() {
    for (Rml::Element* lane : laneElements_) {
        lane->SetClass("drop", false);
    }
    if (rows_) rows_->SetClass("new-track", false);

    if (dragMode_ == DragMode::Clip && dragGroup_) {
        commitDragGroup(dragPendingStart_ - dragOriginalStart_);
    } else if (dragMode_ == DragMode::Clip) {
        if (dragToNewTrack_) {
            const TrackId newTrackId = project_.allocId();
            auto compound = std::make_unique<CompoundCommand>("Move clip to new track");
            compound->add(std::make_unique<AddTrackCommand>(
                newTrackId, "Track " + std::to_string(project_.tracks().size() + 1)));
            compound->add(std::make_unique<MoveClipCommand>(dragClip_, newTrackId, dragPendingStart_));
            undo_.perform(std::move(compound));
            selectedTrack_ = newTrackId;
            selectedClip_ = dragClip_;
        } else if (dragTargetTrack_ != 0) {
            const bool moved = dragPendingStart_ != dragOriginalStart_ || dragTargetTrack_ != dragTrack_;
            if (moved) {
                undo_.perform(
                    std::make_unique<MoveClipCommand>(dragClip_, dragTargetTrack_, dragPendingStart_));
                selectedTrack_ = dragTargetTrack_;
                selectedClip_ = dragClip_;
            }
        }
    } else if (dragMode_ == DragMode::Fader) {
        if (faderPendingValue_ != faderOldValue_) {
            undo_.perform(std::make_unique<SetParamCommand>(
                faderParam_, faderPendingValue_, faderIsPan_ ? "Set pan" : "Set volume"));
        }
        faderIsPan_ = false;
        faderFill_ = nullptr;
        faderParam_ = kInvalidParamId;
        faderTrack_ = 0;
    }

    if (dragMode_ == DragMode::Clip && dragCollapseOnClick_ && !dragMoved_) {
        selectedClips_.clear();
        selectedAutoClips_.clear();
        selectedClip_ = dragClip_;
        selectedTrack_ = dragTrack_;
        refreshClipSelection();
    }

    dragMode_ = DragMode::None;
    dragElement_ = nullptr;
    dragLane_ = nullptr;
    dragGroup_ = false;
    dragCollapseOnClick_ = false;
    dragMoved_ = false;
    dragGroupClips_.clear();
    dragGroupAutos_.clear();
}

void App::beginClipResize(Rml::Element* element, float mouse_x, int edge) {
    const Rml::String& id = element->GetId();
    const std::size_t first = id.find(':');
    const std::size_t second = (first == Rml::String::npos) ? Rml::String::npos
                                                            : id.find(':', first + 1);
    if (first == Rml::String::npos || second == Rml::String::npos) return;

    TrackId trackId = 0;
    ClipId clipId = 0;
    try {
        trackId = std::stoull(id.substr(first + 1, second - first - 1));
        clipId = std::stoull(id.substr(second + 1));
    } catch (...) {
        return;
    }

    const Clip* clip = project_.findClip(trackId, clipId);
    if (!clip) return;

    selectedClips_.clear();
    selectedAutoClips_.clear();
    selectedTrack_ = trackId;
    selectedClip_ = clipId;
    refreshClipSelection();

    clipResizeTrack_ = trackId;
    clipResizeClip_ = clipId;
    clipResizeElement_ = element->GetParentNode();
    clipResizeLane_ = clipResizeElement_ ? clipResizeElement_->GetParentNode() : nullptr;
    clipResizeContent_ =
        clipResizeElement_ ? clipResizeElement_->QuerySelector(".clip-content") : nullptr;
    clipResizeOriginal_ = *clip;
    clipResizePending_ = *clip;
    dragMode_ = edge == 1 ? DragMode::ClipResizeLeft : DragMode::ClipResizeRight;
    (void)mouse_x;
}

void App::updateClipResize(float mouse_x, bool snapToGrid) {
    if ((dragMode_ != DragMode::ClipResizeLeft && dragMode_ != DragMode::ClipResizeRight) ||
        !clipResizeElement_) {
        return;
    }

    const double laneLeft = clipResizeLane_ ? clipResizeLane_->GetAbsoluteLeft() : 0.0;
    const double rawBeat = xToBeat(mouse_x - laneLeft);
    const double mouseBeat = snapToGrid ? snap(rawBeat) : rawBeat;
    const double minLength = snapToGrid ? gridBeatsAt(rawBeat) : kMinFreeBeats;
    const Clip& original = clipResizeOriginal_;
    const double originalEnd = original.startBeats + original.lengthBeats;

    Clip updated = original;
    if (dragMode_ == DragMode::ClipResizeRight) {
        const double end = std::max(mouseBeat, original.startBeats + minLength);
        updated.lengthBeats = end - original.startBeats;
    } else {
        const double start = std::clamp(mouseBeat, 0.0, std::max(0.0, originalEnd - minLength));
        const double delta = start - original.startBeats;
        updated.startBeats = start;
        updated.lengthBeats = std::max(minLength, originalEnd - start);
        if (updated.type == ClipType::Midi) {
            // Keep note positions fixed in the timeline by rebasing them on the
            // new clip start.
            for (MidiNote& note : updated.notes) note.startBeats -= delta;
        } else {
            // Slide the source window by the same amount so the audio content
            // stays at its original timeline position. A negative offset (left
            // expansion before the source start) simply yields silence there.
            updated.offsetSeconds =
                original.offsetSeconds + (timeAt(project_.tempoChanges(), start) -
                                          timeAt(project_.tempoChanges(), original.startBeats));
        }
    }

    const bool unchanged = updated.startBeats == clipResizePending_.startBeats &&
                           updated.lengthBeats == clipResizePending_.lengthBeats &&
                           updated.offsetSeconds == clipResizePending_.offsetSeconds;
    clipResizePending_ = updated;
    if (unchanged) return;

    clipResizeElement_->SetProperty("left", px(beatToX(updated.startBeats)));
    clipResizeElement_->SetProperty(
        "width", px(beatToX(updated.startBeats + updated.lengthBeats) - beatToX(updated.startBeats)));

    if (clipResizeContent_) {
        clipResizeContent_->SetInnerRML("");
        buildClipContent(clipResizeContent_, updated);
    }
}

void App::endClipResize() {
    if (dragMode_ != DragMode::ClipResizeLeft && dragMode_ != DragMode::ClipResizeRight) return;

    const bool changed = clipResizePending_.startBeats != clipResizeOriginal_.startBeats ||
                         clipResizePending_.lengthBeats != clipResizeOriginal_.lengthBeats ||
                         clipResizePending_.offsetSeconds != clipResizeOriginal_.offsetSeconds;
    if (changed && clipResizeClip_ != 0) {
        undo_.perform(std::make_unique<SetClipCommand>(clipResizeTrack_, clipResizePending_));
    }

    clipResizeTrack_ = 0;
    clipResizeClip_ = 0;
    clipResizeElement_ = nullptr;
    clipResizeContent_ = nullptr;
    clipResizeLane_ = nullptr;
    dragMode_ = DragMode::None;
}

void App::addTrack() {
    const TrackId id = project_.allocId();
    const std::string name = "Track " + std::to_string(project_.tracks().size() + 1);
    undo_.perform(std::make_unique<AddTrackCommand>(id, name));
    selectTrack(id);
}

void App::duplicateTrack(TrackId track_id) {
    const Track* source = project_.findTrack(track_id);
    if (!source || track_id == kMasterTrackId) return;

    Track copy = *source;
    copy.id = project_.allocId();
    copy.name = source->name + " copy";

    for (Clip& clip : copy.clips) {
        clip.id = project_.allocId();
        for (MidiNote& note : clip.notes) note.id = project_.allocId();
    }
    for (AutomationClip& lane : copy.automation) lane.id = project_.allocId();
    if (copy.instrument) {
        copy.instrument->id = project_.allocId();
        std::vector<std::uint8_t> state;
        if (engine_.pluginState(source->instrument->id, state)) {
            copy.instrument->state = std::move(state);
        }
    }
    for (std::size_t i = 0; i < copy.inserts.size(); ++i) {
        copy.inserts[i].id = project_.allocId();
        std::vector<std::uint8_t> state;
        if (engine_.pluginState(source->inserts[i].id, state)) {
            copy.inserts[i].state = std::move(state);
        }
    }

    const float volume = project_.params().value(source->volumeParam);

    std::size_t index = project_.tracks().size();
    const std::vector<Track>& tracks = project_.tracks();
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (tracks[i].id == track_id) {
            index = i + 1;
            break;
        }
    }

    auto command = std::make_unique<DuplicateTrackCommand>(std::move(copy), index, volume);
    DuplicateTrackCommand* raw = command.get();
    undo_.perform(std::move(command));

    selectedTrack_ = raw->trackId();
    selectedClip_ = 0;
    selectedClips_.clear();
}

void App::removeTrack(TrackId track_id) {
    if (track_id == 0 || track_id == kMasterTrackId) return;
    if (!project_.findTrack(track_id)) return;

    if (recording_ && recordingTrack_ == track_id) stopRecording();
    if (pianoTrack_ == track_id) closePianoRoll();

    undo_.perform(std::make_unique<RemoveTrackCommand>(track_id));

    if (selectedTrack_ == track_id) {
        selectedTrack_ = 0;
        selectedClip_ = 0;
        if (!project_.tracks().empty()) {
            selectTrack(project_.tracks().front().id);
        } else if (selectedHeader_) {
            selectedHeader_->SetClass("selected", false);
            selectedHeader_ = nullptr;
        }
    }
}

void App::addAudioClip(const std::string& source, const std::string& name, double lengthBeats) {
    if (project_.tracks().empty()) return;

    TrackId trackId = selectedTrack_;
    if (trackId == kMasterTrackId || !project_.findTrack(trackId)) {
        trackId = project_.tracks().front().id;
    }

    Clip clip;
    clip.name = name;
    clip.source = source;
    clip.startBeats = std::clamp(snapFine(project_.transport().positionBeats.load()), 0.0, timelineBeats_);
    clip.lengthBeats = lengthBeats;

    auto command = std::make_unique<AddClipCommand>(trackId, clip, "Add clip");
    AddClipCommand* raw = command.get();
    undo_.perform(std::move(command));

    selectedTrack_ = trackId;
    selectedClip_ = raw->clipId();
    selectedClips_.clear();
    selectedAutoClips_.clear();
}

void App::removeSelection() {
    const std::set<ClipId> clipIds = currentClipSelection();
    const std::set<AutomationClipId> autoIds = selectedAutoClips_;
    if (clipIds.empty() && autoIds.empty()) return;

    const std::size_t count = clipIds.size() + autoIds.size();
    auto compound = std::make_unique<CompoundCommand>(count > 1 ? "Remove items" : "Remove item");
    bool any = false;
    for (const Track* trackPtr : timelineTracks()) {
        const Track& track = *trackPtr;
        for (const Clip& clip : track.clips) {
            if (clipIds.count(clip.id) == 0) continue;
            compound->add(std::make_unique<RemoveClipCommand>(track.id, clip.id, "Remove clip"));
            any = true;
        }
        for (const AutomationClip& clip : track.automation) {
            if (autoIds.count(clip.id) == 0) continue;
            compound->add(
                std::make_unique<RemoveAutomationClipCommand>(track.id, clip.id));
            any = true;
        }
    }
    if (!any) {
        selectedClip_ = 0;
        selectedClips_.clear();
        selectedAutoClips_.clear();
        return;
    }
    undo_.perform(std::move(compound));
    selectedClips_.clear();
    selectedClip_ = 0;
    selectedAutoClips_.clear();
}

void App::addMidiClip() {
    if (project_.tracks().empty()) return;

    TrackId trackId = selectedTrack_;
    if (trackId == kMasterTrackId || !project_.findTrack(trackId)) {
        trackId = project_.tracks().front().id;
    }

    Clip clip;
    clip.type = ClipType::Midi;
    clip.name = "MIDI";
    clip.startBeats = std::clamp(snapFine(project_.transport().positionBeats.load()), 0.0, timelineBeats_);
    clip.lengthBeats = 4.0;

    auto command = std::make_unique<AddClipCommand>(trackId, clip, "Add MIDI clip");
    AddClipCommand* raw = command.get();
    undo_.perform(std::move(command));

    selectedTrack_ = trackId;
    selectedClip_ = raw->clipId();
    selectedClips_.clear();
    selectedAutoClips_.clear();
}

void App::openPianoRoll(TrackId track_id, ClipId clip_id) {
    const Clip* clip = project_.findClip(track_id, clip_id);
    if (!clip || clip->type != ClipType::Midi) return;

    dragMode_ = DragMode::None;
    dragElement_ = nullptr;
    dragLane_ = nullptr;

    pianoTrack_ = track_id;
    pianoClip_ = clip_id;
    selectedNotes_.clear();
    pianoRoll_->SetClass("hidden", false);
    if (prScroll_) {
        prScroll_->SetScrollLeft(0.0f);
        prScroll_->SetScrollTop(0.0f);
    }
    if (prRuler_) prRuler_->SetScrollLeft(0.0f);
    if (prKeys_) prKeys_->SetScrollTop(0.0f);
    buildPianoRoll();

    const MidiNote* first = nullptr;
    for (const MidiNote& note : clip->notes) {
        if (!first || note.startBeats < first->startBeats) first = &note;
    }
    prCenterPitch_ = first ? first->pitch : 60;
    prCenterPending_ = true;
}

void App::closePianoRoll() {
    if (pianoRoll_) pianoRoll_->SetClass("hidden", true);
    pianoTrack_ = 0;
    pianoClip_ = 0;
    selectedNotes_.clear();
}

namespace {

// The user's desktop folder: XDG_DESKTOP_DIR from user-dirs.dirs on Linux
// (it is localized/relocatable), else ~/Desktop, else home.
std::filesystem::path desktopDirectory() {
    namespace fs = std::filesystem;
    const char* home = std::getenv("HOME");
    if (!home || !*home) return {};
    const fs::path homePath(home);
#if !defined(__APPLE__)
    const char* xdgConfig = std::getenv("XDG_CONFIG_HOME");
    const fs::path config =
        (xdgConfig && *xdgConfig) ? fs::path(xdgConfig) : homePath / ".config";
    std::ifstream dirs(config / "user-dirs.dirs");
    std::string line;
    const std::string key = "XDG_DESKTOP_DIR=";
    while (std::getline(dirs, line)) {
        if (line.rfind(key, 0) != 0) continue;
        std::string value = line.substr(key.size());
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        if (value.rfind("$HOME", 0) == 0) value = homePath.string() + value.substr(5);
        std::error_code ec;
        if (!value.empty() && fs::is_directory(value, ec)) return value;
        break;
    }
#endif
    std::error_code ec;
    if (fs::is_directory(homePath / "Desktop", ec)) return homePath / "Desktop";
    return homePath;
}

} // namespace

std::string App::defaultExportPath() const {
    namespace fs = std::filesystem;
    if (!projectPath_.empty()) {
        const fs::path folder(projectPath_);
        std::string name = folder.filename().string();
        if (name.empty()) name = folder.parent_path().filename().string();
        if (name.empty()) name = "mxr-export";
        return (folder / (name + ".wav")).string();
    }
    return (desktopDirectory() / "mxr-export.wav").string();
}

void App::openExportDialog() {
    if (!exportDialog_) return;
    // A path the user picked sticks for this project; saving to (or opening) a
    // different folder moves the default along with it.
    if (exportPathProject_ != projectPath_) {
        exportPath_ = defaultExportPath();
        exportPathProject_ = projectPath_;
    }
    if (Rml::ElementFormControl* path =
            rmlui_dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("ex-path"))) {
        path->SetValue(exportPath_);
    }
    if (Rml::Element* status = document_->GetElementById("ex-status")) {
        status->SetInnerRML("");
    }
    if (exportProgressFill_) exportProgressFill_->SetProperty("width", "0%");
    exportDialog_->SetClass("hidden", false);
}

void App::closeExportDialog() {
    if (exporting_) return; // the render owns the dialog until it finishes
    if (exportDialog_) exportDialog_->SetClass("hidden", true);
}

void App::browseExportPath() {
    const std::string picked = pickSaveFile(exportPath_);
    if (picked.empty()) return;
    exportPath_ = picked;
    if (Rml::ElementFormControl* path =
            rmlui_dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("ex-path"))) {
        path->SetValue(exportPath_);
    }
}

void App::runExport() {
    if (exporting_) return;

    Rml::ElementFormControl* path =
        rmlui_dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("ex-path"));
    Rml::ElementFormControlSelect* depth =
        rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("ex-depth"));
    Rml::ElementFormControlSelect* channels =
        rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("ex-channels"));
    Rml::Element* status = document_->GetElementById("ex-status");

    ExportOptions options;
    options.path = path ? path->GetValue() : exportPath_;
    if (!options.path.empty()) exportPath_ = options.path;
    if (depth && depth->GetValue() == "i16") options.bitDepth = ExportBitDepth::I16;
    if (channels && channels->GetValue() == "mono") options.channels = ExportChannels::Mono;

    project_.transport().playing.store(false);

    exportSession_ = std::make_unique<ExportSession>(project_, engine_, options);
    std::string error;
    if (!exportSession_->start(&error)) {
        exportSession_.reset();
        std::printf("mxr: export failed: %s\n", error.c_str());
        if (status) status->SetInnerRML("Export failed: " + error);
        return;
    }

    exporting_ = true;
    if (status) status->SetInnerRML("Rendering...");
    if (exportProgressFill_) exportProgressFill_->SetProperty("width", "0%");
    if (exportModal_) exportModal_->SetClass("hidden", false);
}

void App::stepExportFrame() {
    if (!exportSession_) {
        exporting_ = false;
        return;
    }

    // Bound each slice so input and windowing stay responsive; the song renders
    // over a handful of frames rather than freezing on one call.
    const double kBudgetMs = 12.0;
    const bool done = exportSession_->step(kBudgetMs);

    if (exportProgressFill_ && !done) {
        const int percent = static_cast<int>(exportSession_->progress() * 100.0f + 0.5f);
        exportProgressFill_->SetProperty("width", std::to_string(percent) + "%");
    }

    if (!done) return;

    const bool ok = exportSession_->succeeded();
    const std::string error = exportSession_->error();
    const std::string exportedPath = exportPath_;
    exportSession_->finish();
    exportSession_.reset();
    exporting_ = false;

    if (exportProgressFill_) exportProgressFill_->SetProperty("width", "0%");
    if (exportModal_) exportModal_->SetClass("hidden", true);

    if (ok) {
        std::printf("mxr: exported to %s\n", exportedPath.c_str());
        if (exportDialog_) exportDialog_->SetClass("hidden", true);
    } else {
        std::printf("mxr: export failed: %s\n", error.c_str());
        if (Rml::Element* status = document_->GetElementById("ex-status")) {
            status->SetInnerRML("Export failed: " + error);
        }
    }
}

void App::buildPianoRoll() {
    if (!prKeys_ || !prGrid_) return;

    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) {
        closePianoRoll();
        return;
    }

    double maxEnd = 0.0;
    for (const MidiNote& note : clip->notes) {
        maxEnd = std::max(maxEnd, note.startBeats + note.lengthBeats);
    }
    prTotalBeats_ = std::max(4.0, std::ceil(maxEnd / 4.0) * 4.0 + 4.0);
    const auto barMarks = collectBarMarks(clip->startBeats, clip->startBeats + prTotalBeats_);

    const float prevTop = prScroll_ ? prScroll_->GetScrollTop() : 0.0f;
    const float prevLeft = prScroll_ ? prScroll_->GetScrollLeft() : 0.0f;

    prKeys_->SetInnerRML("");
    prGrid_->SetInnerRML("");
    prNoteElements_.clear();
    prNoteSpans_.clear();
    prRulerLabels_.clear();
    prVlines_.clear();
    prBarLines_.clear();
    cursorNoteElement_ = nullptr;
    prGrid_->SetProperty("width", px(prTotalBeats_ * prPixelsPerBeat_));
    prGrid_->SetProperty("height", px(kPrRows * prRowHeight_));

    if (prRulerContent_) {
        prRulerContent_->SetInnerRML("");
        prRulerContent_->SetProperty("width", px(prTotalBeats_ * prPixelsPerBeat_));
        for (const auto& mark : barMarks) {
            const double local = mark.first - clip->startBeats;
            Rml::ElementPtr label = document_->CreateElement("div");
            label->SetClass("pr-bar-label", true);
            label->SetProperty("left", px(local * prPixelsPerBeat_ + 3));
            label->SetInnerRML(std::to_string(mark.second));
            prRulerLabels_.emplace_back(local, label.get());
            prRulerContent_->AppendChild(std::move(label));
        }
    }

    for (int row = 0; row < kPrRows; ++row) {
        const int pitch = kPrHighNote - row;
        Rml::ElementPtr key = document_->CreateElement("div");
        key->SetClass("pr-key", true);
        if (isBlackKey(pitch)) key->SetClass("black", true);
        if (pitch % 12 == 0) {
            key->SetInnerRML("C" + std::to_string(pitch / 12 - 1));
        }
        prKeys_->AppendChild(std::move(key));
    }

    for (double beat = 0.0; beat <= prTotalBeats_ + 1e-6; beat += prGridBeats_) {
        Rml::ElementPtr line = document_->CreateElement("div");
        line->SetClass("pr-vline", true);
        line->SetProperty("left", px(beat * prPixelsPerBeat_));
        prVlines_.emplace_back(beat, line.get());
        prGrid_->AppendChild(std::move(line));
    }
    for (const auto& mark : barMarks) {
        const double local = mark.first - clip->startBeats;
        Rml::ElementPtr line = document_->CreateElement("div");
        line->SetClass("pr-vline", true);
        line->SetClass("bar", true);
        line->SetProperty("left", px(local * prPixelsPerBeat_));
        prBarLines_.emplace_back(local, line.get());
        prGrid_->AppendChild(std::move(line));
    }

    for (int row = 0; row <= kPrRows; ++row) {
        Rml::ElementPtr line = document_->CreateElement("div");
        line->SetClass("pr-hline", true);
        line->SetProperty("top", px(row * prRowHeight_));
        prGrid_->AppendChild(std::move(line));
    }

    for (const MidiNote& note : clip->notes) {
        Rml::ElementPtr element = document_->CreateElement("div");
        element->SetClass("pr-note", true);
        if (selectedNotes_.count(note.id)) element->SetClass("selected", true);
        element->SetId("note:" + std::to_string(note.id));
        element->SetProperty("left", px(note.startBeats * prPixelsPerBeat_));
        element->SetProperty("top", px((kPrHighNote - note.pitch) * prRowHeight_));
        element->SetProperty("width", px(note.lengthBeats * prPixelsPerBeat_));
        element->SetProperty("height", px(prRowHeight_ - 1.0));
        shadeNote(element.get(), note.velocity, selectedNotes_.count(note.id) > 0);
        element->AddEventListener("mousedown", this);
        prNoteElements_[note.id] = element.get();
        prNoteSpans_[note.id] = {note.startBeats, note.lengthBeats};
        prGrid_->AppendChild(std::move(element));
    }

    {
        Rml::ElementPtr head = document_->CreateElement("div");
        head->SetClass("pr-playhead", true);
        head->SetId("pr-playhead");
        head->AddEventListener("mousedown", this);
        prPlayhead_ = head.get();
        prGrid_->AppendChild(std::move(head));
        lastPrPlayheadLeft_ = -1.0f;
        prPlayheadVisible_ = false;
    }

    if (prScroll_) {
        prScroll_->SetScrollTop(prevTop);
        prScroll_->SetScrollLeft(prevLeft);
    }
    if (prKeys_) prKeys_->SetScrollTop(prevTop);
    if (prRuler_) prRuler_->SetScrollLeft(prevLeft);
    updateEditorPlayheads();
}

void App::layoutPianoRoll() {
    if (!prGrid_) return;
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) return;

    const double gridWidth = prTotalBeats_ * prPixelsPerBeat_;
    prGrid_->SetProperty("width", px(gridWidth));
    if (prRulerContent_) prRulerContent_->SetProperty("width", px(gridWidth));

    for (const auto& entry : prRulerLabels_) {
        entry.second->SetProperty("left", px(entry.first * prPixelsPerBeat_ + 3));
    }
    for (const auto& entry : prVlines_) {
        entry.second->SetProperty("left", px(entry.first * prPixelsPerBeat_));
    }
    for (const auto& entry : prBarLines_) {
        entry.second->SetProperty("left", px(entry.first * prPixelsPerBeat_));
    }
    for (const MidiNote& note : clip->notes) {
        updateNoteElement(note.id, note);
    }
    updateEditorPlayheads();
}

void App::refreshNoteSelection() {
    if (prGrid_ == nullptr) return;
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) return;
    for (const MidiNote& note : clip->notes) {
        auto it = prNoteElements_.find(note.id);
        if (it == prNoteElements_.end() || it->second == nullptr) continue;
        const bool selected = selectedNotes_.count(note.id) > 0;
        if (it->second->IsClassSet("selected") != selected) {
            it->second->SetClass("selected", selected);
            shadeNote(it->second, note.velocity, selected);
        }
    }
}

void App::updateNoteElement(std::uint64_t note_id, const MidiNote& note) {
    auto it = prNoteElements_.find(note_id);
    if (it == prNoteElements_.end() || it->second == nullptr) return;
    Rml::Element* element = it->second;
    element->SetProperty("left", px(note.startBeats * prPixelsPerBeat_));
    element->SetProperty("top", px((kPrHighNote - note.pitch) * prRowHeight_));
    element->SetProperty("width", px(std::max(2.0, note.lengthBeats * prPixelsPerBeat_)));
}

void App::deleteSelectedNotes() {
    const std::set<std::uint64_t> notes = selectedNotes_;
    deleteNotes(notes);
}

void App::deleteNotes(const std::set<std::uint64_t>& notes) {
    if (notes.empty() || pianoClip_ == 0) return;
    auto compound = std::make_unique<CompoundCommand>("Remove notes");
    for (std::uint64_t noteId : notes) {
        compound->add(std::make_unique<RemoveMidiNoteCommand>(pianoTrack_, pianoClip_, noteId,
                                                              "Remove note"));
    }
    undo_.perform(std::move(compound));
    for (std::uint64_t noteId : notes) selectedNotes_.erase(noteId);
}

namespace {

constexpr float kMinNoteVelocity = 1.0f / 127.0f;

Rml::String velocityText(float velocity) {
    return "Velocity " + std::to_string(static_cast<int>(std::lround(velocity * 127.0f)));
}

} // namespace

// The menu acts on contextNotes_: the selection when the clicked note is part
// of it, otherwise just the clicked note. The slider starts at the earliest
// note's velocity and shifts every note by the same amount.
void App::showNoteContextMenu(float x, float y) {
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) return;
    const MidiNote* first = nullptr;
    for (const MidiNote& note : clip->notes) {
        if (!contextNotes_.count(note.id)) continue;
        if (!first || note.startBeats < first->startBeats ||
            (note.startBeats == first->startBeats && note.pitch < first->pitch)) {
            first = &note;
        }
    }
    if (!first) return;

    const bool multi = contextNotes_.size() > 1;
    showContextMenu(x, y, {{"ctx:removenote", multi ? "Remove notes" : "Remove note"}});

    velocityBase_ = std::clamp(first->velocity, kMinNoteVelocity, 1.0f);
    velocityPending_ = velocityBase_;

    Rml::ElementPtr row = document_->CreateElement("div");
    row->SetClass("ctx-velocity", true);
    Rml::ElementPtr label = document_->CreateElement("div");
    label->SetClass("ctx-velocity-label", true);
    label->SetInnerRML(velocityText(velocityBase_));
    velocityLabel_ = label.get();
    row->AppendChild(std::move(label));

    Rml::ElementPtr slider = document_->CreateElement("div");
    slider->SetClass("fader", true);
    slider->SetId("ctx:velocity");
    slider->AddEventListener("mousedown", this);
    Rml::ElementPtr fill = document_->CreateElement("div");
    fill->SetClass("fader-fill", true);
    fill->SetProperty("width", pct(velocityBase_ * 100.0));
    velocityFill_ = fill.get();
    slider->AppendChild(std::move(fill));
    row->AppendChild(std::move(slider));

    contextMenu_->InsertBefore(std::move(row), contextMenu_->GetFirstChild());
}

void App::beginNoteVelocityDrag(float mouse_x) {
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip || !velocityFill_ || contextNotes_.empty()) return;
    velocityOriginal_.clear();
    for (const MidiNote& note : clip->notes) {
        if (contextNotes_.count(note.id)) velocityOriginal_[note.id] = note.velocity;
    }
    if (velocityOriginal_.empty()) return;
    dragMode_ = DragMode::NoteVelocity;
    updateNoteVelocityDrag(mouse_x);
}

void App::updateNoteVelocityDrag(float mouse_x) {
    if (!velocityFill_) return;
    Rml::Element* slider = velocityFill_->GetParentNode();
    if (!slider) return;
    const float width = slider->GetClientWidth();
    if (width <= 0.0f) return;
    const float ratio =
        std::clamp(static_cast<float>((mouse_x - slider->GetAbsoluteLeft()) / width), 0.0f, 1.0f);
    velocityPending_ = std::max(kMinNoteVelocity, ratio);
    velocityFill_->SetProperty("width", pct(velocityPending_ * 100.0));
    if (velocityLabel_) velocityLabel_->SetInnerRML(velocityText(velocityPending_));

    const float delta = velocityPending_ - velocityBase_;
    for (const auto& [noteId, original] : velocityOriginal_) {
        auto it = prNoteElements_.find(noteId);
        if (it == prNoteElements_.end() || it->second == nullptr) continue;
        shadeNote(it->second, std::clamp(original + delta, kMinNoteVelocity, 1.0f),
                  selectedNotes_.count(noteId) > 0);
    }
}

void App::endNoteVelocityDrag() {
    if (dragMode_ != DragMode::NoteVelocity) return;
    dragMode_ = DragMode::None;

    const float delta = velocityPending_ - velocityBase_;
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (clip && delta != 0.0f) {
        auto compound = std::make_unique<CompoundCommand>(
            velocityOriginal_.size() > 1 ? "Set note velocities" : "Set note velocity");
        bool any = false;
        for (const MidiNote& note : clip->notes) {
            auto it = velocityOriginal_.find(note.id);
            if (it == velocityOriginal_.end()) continue;
            MidiNote updated = note;
            updated.velocity = std::clamp(it->second + delta, kMinNoteVelocity, 1.0f);
            if (updated.velocity == note.velocity) continue;
            compound->add(std::make_unique<MoveMidiNoteCommand>(pianoTrack_, pianoClip_, updated,
                                                                "Set velocity"));
            any = true;
        }
        if (any) undo_.perform(std::move(compound));
    }
    velocityBase_ = velocityPending_;
    velocityOriginal_.clear();
}

void App::copySelection() {
    // Prefer the piano roll's note selection when it is active.
    if (pianoClip_ != 0 && !selectedNotes_.empty()) {
        const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
        if (!clip) return;
        double minStart = std::numeric_limits<double>::max();
        for (const MidiNote& note : clip->notes) {
            if (selectedNotes_.count(note.id)) minStart = std::min(minStart, note.startBeats);
        }
        if (minStart == std::numeric_limits<double>::max()) return;

        noteClipboard_.clear();
        for (const MidiNote& note : clip->notes) {
            if (!selectedNotes_.count(note.id)) continue;
            MidiNote copy = note;
            copy.id = 0;
            copy.startBeats -= minStart;
            noteClipboard_.push_back(copy);
        }
        clipClipboard_.clear();
        return;
    }

    const std::set<ClipId> ids = currentClipSelection();
    if (ids.empty()) return;

    std::vector<Clip> found;
    double minStart = std::numeric_limits<double>::max();
    for (const Track& track : project_.tracks()) {
        for (const Clip& clip : track.clips) {
            if (ids.count(clip.id) == 0) continue;
            found.push_back(clip);
            minStart = std::min(minStart, clip.startBeats);
        }
    }
    if (found.empty()) return;

    clipClipboard_.clear();
    for (Clip& clip : found) {
        clip.startBeats -= minStart;
        for (MidiNote& note : clip.notes) note.id = 0;
        clipClipboard_.push_back(std::move(clip));
    }
    noteClipboard_.clear();
}

void App::pasteClipboard() {
    const double anchor = snapFine(project_.transport().positionBeats.load());

    if (pianoClip_ != 0) {
        if (noteClipboard_.empty()) return;
        auto compound = std::make_unique<CompoundCommand>("Paste notes");
        selectedNotes_.clear();
        for (const MidiNote& src : noteClipboard_) {
            MidiNote note = src;
            note.id = project_.allocId();
            note.startBeats += anchor;
            selectedNotes_.insert(note.id);
            compound->add(
                std::make_unique<AddMidiNoteCommand>(pianoTrack_, pianoClip_, note, "Paste note"));
        }
        undo_.perform(std::move(compound));
        refreshNoteSelection();
        return;
    }

    if (clipClipboard_.empty()) return;

    TrackId target = selectedTrack_;
    if (target == kMasterTrackId || project_.findTrack(target) == nullptr) {
        if (project_.tracks().empty()) return;
        target = project_.tracks().front().id;
    }
    selectedTrack_ = target;

    auto compound = std::make_unique<CompoundCommand>(clipClipboard_.size() > 1 ? "Paste clips"
                                                                                : "Paste clip");
    std::vector<AddClipCommand*> pasted;
    for (const Clip& src : clipClipboard_) {
        Clip copy = src;
        copy.startBeats += anchor;
        for (MidiNote& note : copy.notes) note.id = project_.allocId();
        auto command = std::make_unique<AddClipCommand>(target, std::move(copy), "Paste clip");
        pasted.push_back(command.get());
        compound->add(std::move(command));
    }
    undo_.perform(std::move(compound));

    selectedClips_.clear();
    selectedAutoClips_.clear();
    selectedClip_ = 0;
    for (AddClipCommand* command : pasted) {
        if (selectedClip_ == 0) selectedClip_ = command->clipId();
        selectedClips_.insert(command->clipId());
    }
    refreshClipSelection();
}

bool App::saveProjectToChosen() {
    std::string directory = projectPath_;
    if (directory.empty()) {
        directory = pickFolder();
        if (directory.empty()) return false;
    }
    // Playback carries on through a save (autosave already does this), but a
    // take in progress is finished first so it is included.
    if (recording_) {
        project_.transport().playing.store(false);
        stopRecording();
    }
    std::string error;
    if (!saveProject(project_, engine_, directory, &error)) {
        std::printf("mxr: save failed: %s\n", error.c_str());
        showToast("Save failed: " + error);
        return false;
    }
    projectPath_ = directory;
    markSaved();
    clearRecovery();
    updateWindowTitle();
    std::printf("mxr: saved to %s\n", directory.c_str());
    showToast("Project saved");
    return true;
}

void App::openProjectFromPicker() {
    const std::string directory = pickFolder();
    if (directory.empty()) return;
    if (loadProjectFrom(directory)) {
        projectPath_ = directory;
        clearRecovery();
        updateWindowTitle();
    }
}

bool App::loadProjectFrom(const std::string& directory) {
    project_.transport().playing.store(false);
    // The old project's instances and editor windows go away; leaving them
    // would also let the new project's slot ids pick up the wrong plugins.
    engine_.releaseAllPlugins();
    std::string error;
    if (!loadProject(project_, engine_, directory, &error)) {
        std::printf("mxr: load failed: %s\n", error.c_str());
        showToast("Couldn't open project: " + error);
        // A failed load may have cleared the project part-way; show what is
        // actually there rather than stale timeline elements.
        undo_.clear();
        engine_.pruneAssets(project_, clipClipboard_);
        markSaved();
        engine_.rebuildPlan(project_);
        buildRulerTicks();
        rebuildTimeline();
        return false;
    }
    undo_.clear();
    engine_.pruneAssets(project_, clipClipboard_);
    markSaved();
    selectedTrack_ = project_.tracks().empty() ? 0 : project_.tracks().front().id;
    selectedClip_ = 0;
    selectedNotes_.clear();
    pianoTrack_ = pianoClip_ = 0;
    closePianoRoll();
    closeSlotWindow();
    closeAutomationEditor();
    closeAutomationPicker();
    engine_.rebuildPlan(project_);
    buildRulerTicks();
    rebuildTimeline();
    engine_.setArmedTrack(selectedTrack_);
    std::printf("mxr: opened %s\n", directory.c_str());
    return true;
}

std::string App::recoveryDirectory() {
    namespace fs = std::filesystem;
    const char* home = std::getenv("HOME");
    if (!home || !*home) return {};
#if defined(__APPLE__)
    return (fs::path(home) / "Library" / "Application Support" / "mxr" / "recovery").string();
#else
    const char* xdg = std::getenv("XDG_DATA_HOME");
    const fs::path base = (xdg && *xdg) ? fs::path(xdg) : fs::path(home) / ".local" / "share";
    return (base / "mxr" / "recovery").string();
#endif
}

void App::autosaveTick() {
    constexpr double kAutosaveSeconds = 120.0;
    const double now = nowSeconds();
    if (lastAutosave_ == 0.0) lastAutosave_ = now;
    if (now - lastAutosave_ < kAutosaveSeconds) return;
    if (!isDirty() || recording_ || exporting_ || dragMode_ != DragMode::None) return;

    const std::uint64_t touch = pluginParamTouchCounter().load(std::memory_order_relaxed);
    lastAutosave_ = now;
    if (undo_.version() == autosavedVersion_ && touch == autosavedTouchSerial_) return;

    const std::string directory = recoveryDirectory();
    if (directory.empty()) return;
    std::string error;
    if (!saveProject(project_, engine_, directory, &error, /*reuseExistingAudio=*/true)) {
        std::printf("mxr: autosave failed: %s\n", error.c_str());
        return;
    }
    std::ofstream info(std::filesystem::path(directory) / "recovery_info.csv");
    info << "key,value\n";
    if (!projectPath_.empty()) info << "path," << projectPath_ << "\n";
    autosavedVersion_ = undo_.version();
    autosavedTouchSerial_ = touch;
}

void App::clearRecovery() {
    const std::string directory = recoveryDirectory();
    if (directory.empty()) return;
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
    autosavedVersion_ = 0;
    autosavedTouchSerial_ = 0;
}

void App::offerRecovery() {
    namespace fs = std::filesystem;
    const std::string directory = recoveryDirectory();
    std::error_code ec;
    if (directory.empty() || !fs::exists(fs::path(directory) / "recovery_info.csv", ec)) {
        clearRecovery();  // drop any half-written folder
        return;
    }
    recoveredOriginalPath_.clear();
    std::ifstream info(fs::path(directory) / "recovery_info.csv");
    std::string line;
    while (std::getline(info, line)) {
        if (line.rfind("path,", 0) == 0) recoveredOriginalPath_ = line.substr(5);
    }
    if (!recoverDialog_) return;
    recoverDialog_->SetClass("hidden", false);
    if (unsavedModal_) unsavedModal_->SetClass("hidden", false);
}

void App::resolveRecovery(bool restore) {
    if (recoverDialog_) recoverDialog_->SetClass("hidden", true);
    if (unsavedModal_) unsavedModal_->SetClass("hidden", true);
    if (restore && loadProjectFrom(recoveryDirectory())) {
        // Save goes back to the original folder (or asks for one); until then
        // the restored work counts as unsaved.
        projectPath_ = recoveredOriginalPath_;
        recoveredUnsaved_ = true;
        showToast("Restored unsaved work");
    }
    clearRecovery();
    updateWindowTitle();
}

void App::promptUnsaved(PendingAction action) {
    pendingAction_ = action;
    if (!unsavedDialog_) {
        resolveUnsaved(false, false);
        return;
    }
    unsavedDialog_->SetClass("hidden", false);
    if (unsavedModal_) unsavedModal_->SetClass("hidden", false);
}

void App::resolveUnsaved(bool save, bool proceed) {
    const PendingAction action = pendingAction_;
    if (save && !saveProjectToChosen()) return;  // keep the dialog up
    pendingAction_ = PendingAction::None;
    if (unsavedDialog_) unsavedDialog_->SetClass("hidden", true);
    if (unsavedModal_) unsavedModal_->SetClass("hidden", true);
    if (proceed) runPendingAction(action);
}

void App::runPendingAction(PendingAction action) {
    if (action == PendingAction::Quit) {
        allowClose_ = true;
        if (GLFWwindow* window = glfwGetCurrentContext()) glfwSetWindowShouldClose(window, GLFW_TRUE);
    } else if (action == PendingAction::Open) {
        openProjectFromPicker();
    }
}

void App::updateWindowTitle() {
    std::string title = "mxr";
    if (!projectPath_.empty()) {
        std::string name = projectPath_;
        while (name.size() > 1 && name.back() == '/') name.pop_back();
        const std::size_t slash = name.find_last_of('/');
        title += " - " + (slash == std::string::npos ? name : name.substr(slash + 1));
    }
    if (isDirty()) title += " \xE2\x80\xA2";
    if (title == windowTitle_) return;
    windowTitle_ = title;
    if (GLFWwindow* window = glfwGetCurrentContext()) glfwSetWindowTitle(window, title.c_str());
}

void App::showToast(const Rml::String& message) {
    if (!toast_) return;
    toast_->SetInnerRML(message);
    toast_->SetClass("hidden", false);
    toastUntil_ = nowSeconds() + 2.5;
}

void App::quantizeNotes() {
    if (pianoClip_ == 0) return;
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) return;

    auto compound = std::make_unique<CompoundCommand>("Quantize");
    bool any = false;
    for (const MidiNote& note : clip->notes) {
        if (!selectedNotes_.empty() && !selectedNotes_.count(note.id)) continue;
        const double quantized =
            std::max(0.0, std::round(note.startBeats / prGridBeats_) * prGridBeats_);
        if (quantized == note.startBeats) continue;
        MidiNote updated = note;
        updated.startBeats = quantized;
        compound->add(
            std::make_unique<MoveMidiNoteCommand>(pianoTrack_, pianoClip_, updated, "Quantize"));
        any = true;
    }
    if (any) undo_.perform(std::move(compound));
}

double App::gridBeatsForLabel(const Rml::String& label) {
    if (label == "1/1") return 4.0;
    if (label == "1/2") return 2.0;
    if (label == "1/4") return 1.0;
    if (label == "1/8") return 0.5;
    if (label == "1/16") return 0.25;
    if (label == "1/32") return 0.125;
    if (label == "1/64") return 0.0625;
    if (label == "1/3") return 1.0 / 3.0;
    if (label == "1/6") return 1.0 / 6.0;
    return 0.25;
}

int App::noteEdgeAt(const MidiNote& note, float mouse_x) const {
    return noteEdgeModeForSpan(note.startBeats, note.lengthBeats, mouse_x);
}

int App::noteEdgeModeForSpan(double startBeats, double lengthBeats, float mouse_x) const {
    if (prGrid_ == nullptr) return 0;
    const double localX = mouse_x - prGrid_->GetAbsoluteLeft();
    const double noteLeft = startBeats * prPixelsPerBeat_;
    const double noteWidth = std::max(1.0, lengthBeats * prPixelsPerBeat_);
    const double threshold = std::min(8.0 * uiScale_, noteWidth * 0.5);
    if (localX - noteLeft <= threshold) return 1;
    if (noteLeft + noteWidth - localX <= threshold) return 2;
    return 0;
}

int App::noteEdgeModeForId(const Rml::String& element_id, float mouse_x) const {
    const std::size_t colon = element_id.find(':');
    if (colon == Rml::String::npos) return 0;
    std::uint64_t noteId = 0;
    try {
        noteId = std::stoull(element_id.substr(colon + 1));
    } catch (...) {
        return 0;
    }
    auto it = prNoteSpans_.find(noteId);
    if (it == prNoteSpans_.end()) return 0;
    return noteEdgeModeForSpan(it->second.first, it->second.second, mouse_x);
}

void App::applyGridDivision(const Rml::String& label) {
    prGridLabel_ = label;
    prGridBeats_ = gridBeatsForLabel(label);
    if (pianoClip_ != 0) buildPianoRoll();
}

void App::beginNoteDrag(const Rml::String& element_id, float mouse_x, float mouse_y, int edge) {
    if (!prGrid_ || pianoClip_ == 0) return;

    std::uint64_t noteId = 0;
    try {
        const std::size_t colon = element_id.find(':');
        if (colon == Rml::String::npos) return;
        noteId = std::stoull(element_id.substr(colon + 1));
    } catch (...) {
        return;
    }

    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) return;
    const MidiNote* note = nullptr;
    for (const MidiNote& candidate : clip->notes) {
        if (candidate.id == noteId) {
            note = &candidate;
            break;
        }
    }
    if (!note) return;

    if (edge < 0) {
        edge = noteEdgeAt(*note, mouse_x);
    }

    if (edge == 0) {
        if (!selectedNotes_.count(noteId)) {
            selectedNotes_.clear();
            selectedNotes_.insert(noteId);
            refreshNoteSelection();
        }
        dragNotesOriginal_.clear();
        dragNotesPending_.clear();
        for (const MidiNote& candidate : clip->notes) {
            if (selectedNotes_.count(candidate.id)) {
                dragNotesOriginal_[candidate.id] = candidate;
                dragNotesPending_[candidate.id] = candidate;
            }
        }
        dragGrabNoteId_ = noteId;
        dragNoteGrabBeats_ =
            (mouse_x - prGrid_->GetAbsoluteLeft()) / prPixelsPerBeat_ - note->startBeats;
        dragMode_ = DragMode::MidiMove;
    } else {
        selectedNotes_.clear();
        selectedNotes_.insert(noteId);
        refreshNoteSelection();
        dragResizeId_ = noteId;
        dragResizeOriginal_ = *note;
        dragResizePending_ = *note;
        dragMode_ = edge == 1 ? DragMode::MidiResizeLeft : DragMode::MidiResizeRight;
    }
}

void App::updateNoteDrag(float mouse_x, float mouse_y, bool snapToGrid) {
    if (!prGrid_) return;

    if (dragMode_ == DragMode::MidiMove) {
        const auto grab = dragNotesOriginal_.find(dragGrabNoteId_);
        if (grab == dragNotesOriginal_.end()) return;

        const double mouseBeat = (mouse_x - prGrid_->GetAbsoluteLeft()) / prPixelsPerBeat_;
        const double rawStart = mouseBeat - dragNoteGrabBeats_;
        const double newStart = std::max(
            0.0, snapToGrid ? std::round(rawStart / prGridBeats_) * prGridBeats_ : rawStart);
        const double deltaBeats = newStart - grab->second.startBeats;
        const int row = static_cast<int>(
            std::floor((mouse_y - prGrid_->GetAbsoluteTop()) / prRowHeight_));
        const int deltaPitch =
            std::clamp(kPrHighNote - row, kPrLowNote, kPrHighNote) - grab->second.pitch;

        for (auto& entry : dragNotesOriginal_) {
            MidiNote updated = entry.second;
            updated.startBeats = std::max(0.0, entry.second.startBeats + deltaBeats);
            updated.pitch = std::clamp(entry.second.pitch + deltaPitch, kPrLowNote, kPrHighNote);
            dragNotesPending_[entry.first] = updated;
            updateNoteElement(entry.first, updated);
        }
        return;
    }

    if (dragMode_ != DragMode::MidiResizeLeft && dragMode_ != DragMode::MidiResizeRight) return;

    const double mouseBeat = (mouse_x - prGrid_->GetAbsoluteLeft()) / prPixelsPerBeat_;
    const double originalEnd = dragResizeOriginal_.startBeats + dragResizeOriginal_.lengthBeats;

    const double edgeBeat =
        snapToGrid ? std::round(mouseBeat / prGridBeats_) * prGridBeats_ : mouseBeat;
    const double minLength = snapToGrid ? prGridBeats_ : kMinFreeBeats;

    MidiNote updated = dragResizeOriginal_;
    if (dragMode_ == DragMode::MidiResizeRight) {
        updated.lengthBeats = std::max(minLength, edgeBeat - dragResizeOriginal_.startBeats);
    } else {
        const double start = std::clamp(edgeBeat, 0.0, std::max(0.0, originalEnd - minLength));
        updated.startBeats = start;
        updated.lengthBeats = std::max(minLength, originalEnd - start);
    }

    dragResizePending_ = updated;
    updateNoteElement(dragResizeId_, updated);
}

void App::endNoteDrag() {
    if (dragMode_ == DragMode::MidiMove) {
        auto compound = std::make_unique<CompoundCommand>("Move notes");
        bool any = false;
        for (const auto& entry : dragNotesPending_) {
            const MidiNote& original = dragNotesOriginal_[entry.first];
            const MidiNote& pending = entry.second;
            if (pending.startBeats == original.startBeats && pending.pitch == original.pitch &&
                pending.lengthBeats == original.lengthBeats) {
                continue;
            }
            compound->add(std::make_unique<MoveMidiNoteCommand>(pianoTrack_, pianoClip_, pending,
                                                               "Edit note"));
            any = true;
        }
        if (any) undo_.perform(std::move(compound));
        dragNotesOriginal_.clear();
        dragNotesPending_.clear();
        dragGrabNoteId_ = 0;
        dragMode_ = DragMode::None;
        return;
    }

    if (dragMode_ == DragMode::MidiResizeLeft || dragMode_ == DragMode::MidiResizeRight) {
        const bool changed = dragResizePending_.startBeats != dragResizeOriginal_.startBeats ||
                             dragResizePending_.lengthBeats != dragResizeOriginal_.lengthBeats;
        if (changed && pianoClip_ != 0) {
            undo_.perform(std::make_unique<MoveMidiNoteCommand>(pianoTrack_, pianoClip_,
                                                                dragResizePending_, "Edit note"));
        }
        dragResizeId_ = 0;
        dragMode_ = DragMode::None;
    }
}

void App::beginBoxSelect(float mouse_x, float mouse_y) {
    if (!prGrid_) return;
    dragMode_ = DragMode::SelectBox;
    boxMoved_ = false;
    boxStartX_ = mouse_x;
    boxStartY_ = mouse_y;
    boxBaseSelection_ = selectedNotes_;

    Rml::ElementPtr box = document_->CreateElement("div");
    box->SetClass("note-select-box", true);
    box->SetProperty("left", px(0));
    box->SetProperty("top", px(0));
    box->SetProperty("width", px(0));
    box->SetProperty("height", px(0));
    boxElement_ = box.get();
    prGrid_->AppendChild(std::move(box));
}

void App::updateBoxSelect(float mouse_x, float mouse_y) {
    if (!prGrid_ || !boxElement_) return;

    if (std::abs(mouse_x - boxStartX_) > 3.0f || std::abs(mouse_y - boxStartY_) > 3.0f) {
        boxMoved_ = true;
    }

    const double left = std::min(boxStartX_, mouse_x) - prGrid_->GetAbsoluteLeft();
    const double top = std::min(boxStartY_, mouse_y) - prGrid_->GetAbsoluteTop();
    const double width = std::abs(mouse_x - boxStartX_);
    const double height = std::abs(mouse_y - boxStartY_);

    boxElement_->SetProperty("left", px(left));
    boxElement_->SetProperty("top", px(top));
    boxElement_->SetProperty("width", px(std::max(1.0, width)));
    boxElement_->SetProperty("height", px(std::max(1.0, height)));

    if (!boxMoved_) return;

    selectedNotes_ = boxBaseSelection_;
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (clip) {
        for (const MidiNote& note : clip->notes) {
            const double nx = note.startBeats * prPixelsPerBeat_;
            const double ny = (kPrHighNote - note.pitch) * prRowHeight_;
            const double nw = note.lengthBeats * prPixelsPerBeat_;
            const bool enclosed = nx < left + width && nx + nw > left && ny < top + height &&
                                  ny + prRowHeight_ > top;
            if (enclosed) selectedNotes_.insert(note.id);
            const bool selected = enclosed || boxBaseSelection_.count(note.id) > 0;
            auto it = prNoteElements_.find(note.id);
            if (it != prNoteElements_.end() && it->second != nullptr &&
                it->second->IsClassSet("selected") != selected) {
                it->second->SetClass("selected", selected);
                shadeNote(it->second, note.velocity, selected);
            }
        }
    }
}

void App::endBoxSelect() {
    if (!boxMoved_) {
        selectedNotes_.clear();
        refreshNoteSelection();
    }
    if (boxElement_ && boxElement_->GetParentNode()) {
        boxElement_->GetParentNode()->RemoveChild(boxElement_);
    }
    boxElement_ = nullptr;
    boxMoved_ = false;
    boxBaseSelection_.clear();
    dragMode_ = DragMode::None;
}

bool App::isClipSelected(TrackId track_id, ClipId clip_id) const {
    if (!selectedClips_.empty()) return selectedClips_.count(clip_id) > 0;
    return track_id == selectedTrack_ && clip_id == selectedClip_;
}

bool App::isAutomationSelected(AutomationClipId clip_id) const {
    return selectedAutoClips_.count(clip_id) > 0;
}

std::set<ClipId> App::currentClipSelection() const {
    if (!selectedClips_.empty()) return selectedClips_;
    if (selectedClip_ != 0) return {selectedClip_};
    return {};
}

std::set<AutomationClipId> App::currentAutomationSelection() const {
    return selectedAutoClips_;
}

void App::refreshClipSelection() {
    if (!document_) return;
    for (const Track* trackPtr : timelineTracks()) {
        const Track& track = *trackPtr;
        for (const Clip& clip : track.clips) {
            Rml::Element* element = document_->GetElementById(makeClipId(track.id, clip.id));
            if (element) element->SetClass("selected", isClipSelected(track.id, clip.id));
        }
        for (const AutomationClip& clip : track.automation) {
            Rml::Element* element =
                document_->GetElementById(makeAutomationId(track.id, clip.id));
            if (element) element->SetClass("selected", isAutomationSelected(clip.id));
        }
    }
}

void App::beginTimelineSelect(float mouse_x, float mouse_y) {
    if (!timeline_) return;
    dragMode_ = DragMode::TimelineSelect;
    boxMoved_ = false;
    boxStartX_ = mouse_x;
    boxStartY_ = mouse_y;
    boxBaseSelection_.clear();
    boxBaseAutoSelection_.clear();

    Rml::ElementPtr box = document_->CreateElement("div");
    box->SetClass("clip-select-box", true);
    box->SetProperty("left", px(0));
    box->SetProperty("top", px(0));
    box->SetProperty("width", px(0));
    box->SetProperty("height", px(0));
    boxElement_ = box.get();
    timeline_->AppendChild(std::move(box));
}

void App::updateTimelineSelect(float mouse_x, float mouse_y) {
    if (!timeline_ || !boxElement_) return;

    if (std::abs(mouse_x - boxStartX_) > 3.0f || std::abs(mouse_y - boxStartY_) > 3.0f) {
        boxMoved_ = true;
    }

    const double left = std::min(boxStartX_, mouse_x) - timeline_->GetAbsoluteLeft();
    const double top = std::min(boxStartY_, mouse_y) - timeline_->GetAbsoluteTop();
    const double right = std::max(boxStartX_, mouse_x) - timeline_->GetAbsoluteLeft();
    const double bottom = std::max(boxStartY_, mouse_y) - timeline_->GetAbsoluteTop();

    boxElement_->SetProperty("left", px(left));
    boxElement_->SetProperty("top", px(top));
    boxElement_->SetProperty("width", px(std::max(1.0, right - left)));
    boxElement_->SetProperty("height", px(std::max(1.0, bottom - top)));

    if (!boxMoved_) return;

    const double origin_x = timeline_->GetAbsoluteLeft();
    const double origin_y = timeline_->GetAbsoluteTop();
    std::set<ClipId> selection = boxBaseSelection_;
    for (const Track& track : project_.tracks()) {
        for (const Clip& clip : track.clips) {
            Rml::Element* element = document_->GetElementById(makeClipId(track.id, clip.id));
            if (!element) continue;
            const double clip_left = element->GetAbsoluteLeft() - origin_x;
            const double clip_top = element->GetAbsoluteTop() - origin_y;
            const double clip_right = clip_left + element->GetOffsetWidth();
            const double clip_bottom = clip_top + element->GetOffsetHeight();
            if (clip_left < right && clip_right > left && clip_top < bottom && clip_bottom > top) {
                selection.insert(clip.id);
            }
        }
    }
    std::set<AutomationClipId> autoSelection = boxBaseAutoSelection_;
    for (const Track* trackPtr : timelineTracks()) {
        const Track& track = *trackPtr;
        for (const AutomationClip& clip : track.automation) {
            Rml::Element* element = document_->GetElementById(makeAutomationId(track.id, clip.id));
            if (!element) continue;
            const double clip_left = element->GetAbsoluteLeft() - origin_x;
            const double clip_top = element->GetAbsoluteTop() - origin_y;
            const double clip_right = clip_left + element->GetOffsetWidth();
            const double clip_bottom = clip_top + element->GetOffsetHeight();
            if (clip_left < right && clip_right > left && clip_top < bottom && clip_bottom > top) {
                autoSelection.insert(clip.id);
            }
        }
    }
    selectedClips_ = std::move(selection);
    selectedAutoClips_ = std::move(autoSelection);
    selectedClip_ = 0;
    refreshClipSelection();

    if (!selectedClips_.empty()) {
        TrackId primary = 0;
        for (const Track& track : project_.tracks()) {
            if (primary != 0) break;
            for (const Clip& clip : track.clips) {
                if (selectedClips_.count(clip.id) != 0) {
                    primary = track.id;
                    break;
                }
            }
        }
        if (primary != 0 && primary != selectedTrack_) {
            if (selectedHeader_) selectedHeader_->SetClass("selected", false);
            selectedTrack_ = primary;
            selectedHeader_ = document_->GetElementById(makeTrackId(primary));
            if (selectedHeader_) selectedHeader_->SetClass("selected", true);
        }
    }
}

void App::endTimelineSelect() {
    if (!boxMoved_) {
        selectedClips_.clear();
        selectedAutoClips_.clear();
        selectedClip_ = 0;
        refreshClipSelection();
    }
    if (boxElement_ && boxElement_->GetParentNode()) {
        boxElement_->GetParentNode()->RemoveChild(boxElement_);
    }
    boxElement_ = nullptr;
    boxMoved_ = false;
    boxBaseSelection_.clear();
    boxBaseAutoSelection_.clear();
    dragMode_ = DragMode::None;
}

// Copies the selected notes into the bar after the last selected note's bar,
// keeping the first note's offset into its bar. Note starts are clip-relative,
// so bars are looked up on the timeline. The clip grows to the end of the bar
// holding the last copy when the copies would run past it.
void App::duplicateSelectedNotes() {
    const Clip* clip = project_.findClip(pianoTrack_, pianoClip_);
    if (!clip) return;

    double firstStart = std::numeric_limits<double>::max();
    double lastStart = std::numeric_limits<double>::lowest();
    for (const MidiNote& note : clip->notes) {
        if (!selectedNotes_.count(note.id)) continue;
        firstStart = std::min(firstStart, note.startBeats);
        lastStart = std::max(lastStart, note.startBeats);
    }
    if (firstStart > lastStart) return;

    const double origin = clip->startBeats;
    const double firstBar = project_.barRangeAt(origin + firstStart, 1).startBeats;
    const double nextBar = project_.barRangeAt(origin + lastStart, 1).endBeats;
    const double shift = nextBar - firstBar;
    if (shift <= 0.0) return;

    Clip updated = *clip;
    std::set<std::uint64_t> newIds;
    double copiesEnd = 0.0;
    for (const MidiNote& note : clip->notes) {
        if (!selectedNotes_.count(note.id)) continue;
        MidiNote copy = note;
        copy.id = project_.allocId();
        copy.startBeats += shift;
        copiesEnd = std::max(copiesEnd, copy.startBeats + copy.lengthBeats);
        newIds.insert(copy.id);
        updated.notes.push_back(copy);
    }
    if (copiesEnd > updated.lengthBeats + 1e-9) {
        const double endBar = project_.barRangeAt(origin + copiesEnd - 1e-6, 1).endBeats;
        updated.lengthBeats = std::max(copiesEnd, endBar - origin);
    }

    selectedNotes_ = std::move(newIds);
    undo_.perform(std::make_unique<SetClipCommand>(pianoTrack_, std::move(updated),
                                                   "Duplicate notes"));
    refreshNoteSelection();
}

void App::duplicateSelection() {
    if (pianoClip_ != 0 && !selectedNotes_.empty()) {
        duplicateSelectedNotes();
        return;
    }
    const std::set<ClipId> clipIds = currentClipSelection();
    const std::set<AutomationClipId> autoIds = selectedAutoClips_;
    if (clipIds.empty() && autoIds.empty()) return;

    std::vector<std::pair<TrackId, Clip>> foundClips;
    std::vector<std::pair<TrackId, AutomationClip>> foundAuto;
    double min_start = 0.0;
    double max_end = 0.0;
    bool has_bounds = false;
    auto extendBounds = [&](double start, double end) {
        if (!has_bounds) {
            min_start = start;
            max_end = end;
            has_bounds = true;
        } else {
            min_start = std::min(min_start, start);
            max_end = std::max(max_end, end);
        }
    };
    for (const Track* trackPtr : timelineTracks()) {
        const Track& track = *trackPtr;
        for (const Clip& clip : track.clips) {
            if (clipIds.count(clip.id) == 0) continue;
            foundClips.emplace_back(track.id, clip);
            extendBounds(clip.startBeats, clip.startBeats + clip.lengthBeats);
        }
        for (const AutomationClip& clip : track.automation) {
            if (autoIds.count(clip.id) == 0) continue;
            foundAuto.emplace_back(track.id, clip);
            extendBounds(clip.startBeats, clip.startBeats + clip.lengthBeats);
        }
    }
    if (foundClips.empty() && foundAuto.empty()) return;

    const double shift = max_end - min_start;
    auto compound = std::make_unique<CompoundCommand>("Duplicate");

    std::vector<AddClipCommand*> newClips;
    std::vector<AddAutomationClipCommand*> newAuto;
    for (auto& entry : foundClips) {
        Clip copy = entry.second;
        copy.startBeats += shift;
        for (MidiNote& note : copy.notes) note.id = project_.allocId();
        auto command =
            std::make_unique<AddClipCommand>(entry.first, std::move(copy), "Duplicate clip");
        newClips.push_back(command.get());
        compound->add(std::move(command));
    }
    for (auto& entry : foundAuto) {
        AutomationClip copy = entry.second;
        copy.id = 0;
        copy.startBeats += shift;
        for (AutomationPoint& point : copy.points) point.beat += shift;
        auto command = std::make_unique<AddAutomationClipCommand>(entry.first, copy,
                                                                  "Duplicate automation");
        newAuto.push_back(command.get());
        compound->add(std::move(command));
    }
    undo_.perform(std::move(compound));

    std::set<ClipId> newClipIds;
    for (AddClipCommand* command : newClips) newClipIds.insert(command->clipId());
    std::set<AutomationClipId> newAutoIds;
    for (AddAutomationClipCommand* command : newAuto) newAutoIds.insert(command->automationId());

    selectedClips_ = std::move(newClipIds);
    selectedClip_ = 0;
    selectedAutoClips_ = std::move(newAutoIds);
    refreshClipSelection();
}

void App::showContextMenu(float x, float y,
                          const std::vector<std::pair<Rml::String, Rml::String>>& items) {
    if (!contextMenu_) return;
    velocityFill_ = velocityLabel_ = nullptr;
    contextMenu_->SetClass("color-menu", false);
    contextMenu_->SetInnerRML("");
    for (const auto& item : items) {
        Rml::ElementPtr entry = document_->CreateElement("div");
        entry->SetClass("ctx-item", true);
        entry->SetId(item.first);
        entry->SetInnerRML(item.second);
        entry->AddEventListener("mouseup", this);
        contextMenu_->AppendChild(std::move(entry));
    }
    contextMenu_->SetProperty("left", px(x));
    contextMenu_->SetProperty("top", px(y));
    contextMenu_->SetClass("hidden", false);
}

void App::showColorMenu(float x, float y, TrackId track_id) {
    if (!contextMenu_) return;
    velocityFill_ = velocityLabel_ = nullptr;
    contextMenu_->SetClass("color-menu", true);
    contextMenu_->SetInnerRML("");
    for (int i = 0; i < kTrackColorCount; ++i) {
        Rml::ElementPtr entry = document_->CreateElement("div");
        entry->SetClass("ctx-color", true);
        entry->SetId("ctx:color:" + std::to_string(track_id) + ":" + std::to_string(i));
        entry->SetProperty("background", kTrackColors[i].base);
        entry->AddEventListener("mouseup", this);
        contextMenu_->AppendChild(std::move(entry));
    }
    contextMenu_->SetProperty("left", px(x));
    contextMenu_->SetProperty("top", px(y));
    contextMenu_->SetClass("hidden", false);
}

void App::hideContextMenu() {
    if (contextMenu_) contextMenu_->SetClass("hidden", true);
}

void App::handleGridDoubleClick(Rml::Element* target, float mouse_x, float mouse_y) {
    if (!prGrid_ || pianoClip_ == 0) return;

    if (target) {
        const Rml::String& id = target->GetId();
        const std::size_t colon = id.find(':');
        if (colon != Rml::String::npos && id.compare(0, 4, "note") == 0) {
            return; // double-clicking an existing note does nothing
        }
    }

    const double x = static_cast<double>(mouse_x) - prGrid_->GetAbsoluteLeft();
    const double y = static_cast<double>(mouse_y) - prGrid_->GetAbsoluteTop();
    const double columnWidth = prGridBeats_ * prPixelsPerBeat_;
    int step = static_cast<int>(std::floor(x / columnWidth));
    int row = static_cast<int>(std::floor(y / prRowHeight_));
    const int maxStep = std::max(0, static_cast<int>(std::floor(prTotalBeats_ / prGridBeats_)) - 1);
    step = std::clamp(step, 0, maxStep);
    row = std::clamp(row, 0, kPrRows - 1);

    MidiNote note;
    note.pitch = kPrHighNote - row;
    note.startBeats = step * prGridBeats_;
    note.lengthBeats = prGridBeats_;

    undo_.perform(std::make_unique<AddMidiNoteCommand>(
        pianoTrack_, pianoClip_, note, "Add note"));
}

void App::scanPlugins() {
    if (pluginHosts_.empty()) {
        model_.plugin_status = "Plugins: disabled";
    } else {
        scannedPlugins_.clear();
        for (auto& host : pluginHosts_) {
            host->scan();
            const std::vector<PluginInfo>& found = host->plugins();
            scannedPlugins_.insert(scannedPlugins_.end(), found.begin(), found.end());
        }
        std::printf("mxr: found %zu plugin(s)\n", scannedPlugins_.size());
        for (const PluginInfo& info : scannedPlugins_) {
            std::printf("mxr:   [%s] %s (%s) [%s]\n         uid=%s\n         path=%s\n",
                        info.isInstrument ? "inst" : "fx", info.name.c_str(),
                        info.vendor.c_str(), info.format.c_str(), info.uid.c_str(),
                        info.path.c_str());
        }
        model_.plugin_status = "Plugins: " + std::to_string(scannedPlugins_.size());
    }
    model_handle_.DirtyVariable("plugin_status");

    if (slotMode_ != SlotMode::None) buildSlotWindow();
}

void App::openSlotWindow(TrackId track_id, SlotMode mode, std::uint64_t focus_slot) {
    if (!slotWindow_ || !project_.findTrack(track_id)) return;
    slotMode_ = mode;
    slotTrack_ = track_id;
    slotFocus_ = focus_slot;
    model_.plugin_filter.clear();
    lastPluginFilter_.clear();
    model_handle_.DirtyVariable("plugin_filter");
    buildSlotWindow();
    slotWindow_->SetClass("hidden", false);
}

void App::closeSlotWindow() {
    if (slotWindow_) slotWindow_->SetClass("hidden", true);
    slotMode_ = SlotMode::None;
    slotTrack_ = 0;
    slotFocus_ = 0;
}

void App::buildSlotWindow() {
    if (!slotWindow_ || slotMode_ == SlotMode::None) return;
    const Track* track = project_.findTrack(slotTrack_);
    if (!track) {
        closeSlotWindow();
        return;
    }

    if (swTitle_) {
        swTitle_->SetInnerRML((slotMode_ == SlotMode::Plugins ? "Plugins - " : "Source - ") +
                              track->name);
    }

    if (swChain_) {
        swChain_->SetInnerRML("");

        if (slotMode_ == SlotMode::Source) {
            if (track->instrument) {
                Rml::ElementPtr item = document_->CreateElement("div");
                item->SetClass("chain-item", true);
                item->SetClass("active", true);

                Rml::ElementPtr label = document_->CreateElement("span");
                label->SetClass("chain-name", true);
                label->SetInnerRML(track->instrument->name);
                item->AppendChild(std::move(label));

                Rml::ElementPtr remove = document_->CreateElement("button");
                remove->SetId("instrumentx:" + std::to_string(track->id));
                remove->SetInnerRML("x");
                remove->AddEventListener("mouseup", this);
                item->AppendChild(std::move(remove));

                swChain_->AppendChild(std::move(item));
            } else {
                Rml::ElementPtr audio = document_->CreateElement("div");
                audio->SetClass("chain-item", true);
                audio->SetClass("active", true);
                audio->SetInnerRML("Audio (clips)");
                swChain_->AppendChild(std::move(audio));
            }
        } else {
            if (track->inserts.empty()) {
                Rml::ElementPtr empty = document_->CreateElement("div");
                empty->SetClass("sw-empty", true);
                empty->SetInnerRML("No plugins. Add one from the list.");
                swChain_->AppendChild(std::move(empty));
            }

            for (std::size_t i = 0; i < track->inserts.size(); ++i) {
                const PluginSlot& slot = track->inserts[i];
                const std::string base =
                    std::to_string(track->id) + ":" + std::to_string(slot.id);

                Rml::ElementPtr item = document_->CreateElement("div");
                item->SetClass("chain-item", true);
                if (slot.id == slotFocus_) item->SetClass("active", true);

                Rml::ElementPtr label = document_->CreateElement("span");
                label->SetClass("chain-name", true);
                label->SetInnerRML(slot.name);
                item->AppendChild(std::move(label));

                Rml::ElementPtr up = document_->CreateElement("button");
                up->SetId("chainup:" + base);
                up->SetInnerRML("^");
                if (i > 0) up->AddEventListener("mouseup", this);
                else up->SetClass("disabled", true);
                item->AppendChild(std::move(up));

                Rml::ElementPtr down = document_->CreateElement("button");
                down->SetId("chaindown:" + base);
                down->SetInnerRML("v");
                if (i + 1 < track->inserts.size()) down->AddEventListener("mouseup", this);
                else down->SetClass("disabled", true);
                item->AppendChild(std::move(down));

                Rml::ElementPtr remove = document_->CreateElement("button");
                remove->SetId("chainx:" + base);
                remove->SetInnerRML("x");
                remove->AddEventListener("mouseup", this);
                item->AppendChild(std::move(remove));

                swChain_->AppendChild(std::move(item));
            }
        }
    }

    buildBrowserList();
    lastPluginFilter_ = model_.plugin_filter;
}

void App::buildBrowserList() {
    if (!swList_) return;
    swList_->SetInnerRML("");

    const bool wantInstruments = slotMode_ == SlotMode::Source;

    // A source track can be backed by audio clips instead of an instrument, so
    // offer that alongside the instruments so the user can switch back.
    if (wantInstruments) {
        Rml::ElementPtr audio = document_->CreateElement("div");
        audio->SetClass("browser-item", true);
        audio->SetId("browser:audio");
        audio->AddEventListener("mouseup", this);
        audio->SetInnerRML("Audio (Clips)");
        swList_->AppendChild(std::move(audio));
    }

    std::string lowered;
    for (char c : model_.plugin_filter) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }

    if (scannedPlugins_.empty()) {
        Rml::ElementPtr empty = document_->CreateElement("div");
        empty->SetClass("sw-empty", true);
        empty->SetInnerRML(!pluginHosts_.empty() ? "No plugins found. Use Scan Plugins."
                                                 : "Plugin hosting disabled");
        swList_->AppendChild(std::move(empty));
        return;
    }

    std::vector<std::size_t> visible;
    for (std::size_t i = 0; i < scannedPlugins_.size(); ++i) {
        const PluginInfo& info = scannedPlugins_[i];
        if (info.isInstrument != wantInstruments) continue;

        if (!lowered.empty()) {
            std::string hay = info.name + " " + info.vendor;
            for (char& c : hay) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (hay.find(lowered) == std::string::npos) continue;
        }
        visible.push_back(i);
    }

    if (visible.empty()) {
        Rml::ElementPtr empty = document_->CreateElement("div");
        empty->SetClass("sw-empty", true);
        empty->SetInnerRML(wantInstruments ? "No instruments found." : "No effects found.");
        swList_->AppendChild(std::move(empty));
        return;
    }

    // Group by display name so classes that share a name get a UID suffix.
    std::map<std::string, std::vector<std::size_t>> groups;
    for (std::size_t i : visible) {
        const PluginInfo& info = scannedPlugins_[i];
        groups[info.name + "\n" + info.vendor].push_back(i);
    }

    std::map<std::size_t, std::string> suffix;
    for (const auto& entry : groups) {
        const std::vector<std::size_t>& members = entry.second;
        if (members.size() < 2) continue;
        std::vector<std::string> uids;
        uids.reserve(members.size());
        for (std::size_t i : members) uids.push_back(scannedPlugins_[i].uid);
        const std::vector<std::string> labels = disambiguateUids(uids);
        for (std::size_t m = 0; m < members.size(); ++m) suffix[members[m]] = labels[m];
    }

    for (std::size_t i : visible) {
        const PluginInfo& info = scannedPlugins_[i];
        std::string label = info.name;
        const auto it = suffix.find(i);
        if (it != suffix.end()) label += " <span class=\"muted\">(" + it->second + ")</span>";

        Rml::ElementPtr item = document_->CreateElement("div");
        item->SetClass("browser-item", true);
        item->SetId("browser:" + std::to_string(i));
        item->AddEventListener("mouseup", this);
        item->SetInnerRML(label + " <span class=\"muted\">" + info.vendor + "</span>");
        swList_->AppendChild(std::move(item));
    }
}

void App::addPluginToTrack(TrackId track_id, std::size_t plugin_index) {
    if (plugin_index >= scannedPlugins_.size()) return;
    if (!project_.findTrack(track_id)) return;

    const PluginInfo& info = scannedPlugins_[plugin_index];
    PluginSlot slot;
    slot.id = project_.allocId();
    slot.pluginId = info.id;
    slot.name = info.name;
    slot.path = info.path;
    slot.uid = info.uid;
    slotFocus_ = slot.id;

    if (slotMode_ == SlotMode::Source) {
        undo_.perform(
            std::make_unique<SetInstrumentCommand>(track_id, std::move(slot), "Set instrument"));
    } else {
        undo_.perform(std::make_unique<AddPluginCommand>(track_id, std::move(slot), "Add plugin"));
    }
}

void App::removeInstrument(TrackId track_id) {
    if (!project_.findInstrument(track_id)) return;
    slotFocus_ = 0;
    undo_.perform(std::make_unique<SetInstrumentCommand>(track_id, std::nullopt, "Remove instrument"));
}

void App::removePlugin(TrackId track_id, std::uint64_t slot_id) {
    if (slotFocus_ == slot_id) slotFocus_ = 0;
    undo_.perform(std::make_unique<RemovePluginCommand>(track_id, slot_id, "Remove plugin"));
}

void App::movePlugin(TrackId track_id, std::uint64_t slot_id, int delta) {
    const Track* track = project_.findTrack(track_id);
    if (!track || delta == 0) return;

    std::size_t index = 0;
    bool found = false;
    for (std::size_t i = 0; i < track->inserts.size(); ++i) {
        if (track->inserts[i].id == slot_id) {
            index = i;
            found = true;
            break;
        }
    }
    if (!found) return;

    const int target = static_cast<int>(index) + delta;
    if (target < 0 || target >= static_cast<int>(track->inserts.size())) return;

    undo_.perform(std::make_unique<MovePluginCommand>(
        track_id, slot_id, static_cast<std::size_t>(target)));
}

void App::selectTrack(TrackId track_id) {
    if (!project_.findTrack(track_id)) return;
    if (selectedHeader_) selectedHeader_->SetClass("selected", false);
    selectedTrack_ = track_id;
    selectedClip_ = 0;
    selectedClips_.clear();
    selectedAutoClips_.clear();
    selectedHeader_ = document_ ? document_->GetElementById(makeTrackId(track_id)) : nullptr;
    if (selectedHeader_) selectedHeader_->SetClass("selected", true);
    refreshClipSelection();
}

void App::toggleTrackFlag(TrackId track_id, bool solo) {
    const Track* track = project_.findTrack(track_id);
    if (!track) return;
    const ParamId param = solo ? track->soloParam : track->muteParam;
    if (param == kInvalidParamId) return;
    const float next = project_.params().value(param) > 0.5f ? 0.0f : 1.0f;
    undo_.perform(
        std::make_unique<SetParamCommand>(param, next, solo ? "Solo track" : "Mute track"));
}

void App::toggleRecord(TrackId track_id) {
    if (recording_ && recordingTrack_ == track_id) {
        stopRecording();
        return;
    }
    if (recording_) stopRecording();
    startRecording(track_id);
}

void App::startRecording(TrackId track_id) {
    if (track_id == kMasterTrackId) return; // the master bus records nothing
    const Track* track = project_.findTrack(track_id);
    if (!track) return;

    recording_ = true;
    recordingTrack_ = track_id;
    // Provisional for the count-in: instrument takes capture MIDI during the
    // pre-roll, audio takes defer opening the input to the downbeat.
    recordingAudio_ = !track->instrument.has_value();
    recordingCountIn_ = false;
    const double recordStart =
        std::clamp(snapFine(project_.transport().positionBeats.load()), 0.0, timelineBeats_);
    recordingStartBeat_ = recordStart;
    recordingNotes_.clear();
    recordingPitch_.clear();
    activeNotes_.clear();
    recordingActiveElements_.clear();
    recordingWaveElements_.clear();
    recordingWaveDisplay_.clear();
    recordingWaveScale_ = 0.0f;
    audioRecordPreviews_.clear();

    recordingStartedPlayback_ = !project_.transport().playing.load();
    project_.transport().playing.store(true);

    // With the metronome on, roll the timeline back one measure and count in, so
    // the take lands exactly where the playhead was when rec was hit.
    if (project_.transport().metronome.load()) {
        const TimeSignature ts = project_.timeSignatureAt(recordStart);
        const double measure = std::max(1.0, ts.numerator * 4.0 / ts.denominator);
        countInEndBeat_ = recordStart;
        countInActive_ = true;
        recordingCountIn_ = true;
        project_.transport().positionBeats.store(recordStart - measure);
        if (track->instrument) {
            // Start the take at the count-in so notes played early are kept;
            // unplayed count-in silence is trimmed at the downbeat.
            recordingStartBeat_ = recordStart - measure;
            engine_.setArmedTrack(track_id);
        }
        // Audio input stays closed during the count-in so the clicks are not
        // captured; it opens at the downbeat in beginRecordingCapture().
    } else {
        countInActive_ = false;
        beginRecordingCapture();
    }

    if (Rml::Element* button = document_->GetElementById("record:" + std::to_string(track_id))) {
        button->SetClass("active", true);
    }

    ensureRecordingPreview();
}

void App::beginRecordingCapture() {
    const Track* track = project_.findTrack(recordingTrack_);
    if (!track) return;

    // Audio tracks capture from the selected input; instrument tracks listen
    // for live MIDI so the instrument can be recorded as notes.
    recordingAudio_ = !track->instrument.has_value();
    if (recordingAudio_) {
        recordingAudio_ = engine_.startAudioRecording(engine_.audioInputDeviceId());
    } else {
        engine_.setArmedTrack(recordingTrack_);
    }
}

bool App::recordingPlayedDuringCountIn() const {
    for (const MidiNote& note : recordingNotes_) {
        if (note.startBeats < countInEndBeat_) return true;
    }
    for (const auto& active : activeNotes_) {
        if (active.second.first < countInEndBeat_) return true;
    }
    for (const AutomationPoint& point : recordingPitch_) {
        if (point.beat < countInEndBeat_) return true;
    }
    return false;
}

std::vector<std::pair<int, TrackId>> App::audioRecordPlan() const {
    std::vector<std::pair<int, TrackId>> plan;
    const std::vector<TrackId>& routes = project_.audioInputRoutes();
    for (int channel = 0; channel < static_cast<int>(routes.size()); ++channel) {
        if (routes[static_cast<std::size_t>(channel)] != 0) {
            plan.emplace_back(channel, routes[static_cast<std::size_t>(channel)]);
        }
    }
    return plan;
}

void App::ensureRecordingPreview() {
    if (!recording_) return;
    // The count-in is visually silent: no recording strip until it finishes.
    if (countInActive_) return;

    if (recordingAudio_) {
        if (!audioRecordPreviews_.empty()) return;
        std::vector<std::pair<int, TrackId>> plan = audioRecordPlan();
        if (plan.empty() && recordingTrack_ != 0) plan.emplace_back(0, recordingTrack_);
        for (const auto& entry : plan) {
            Rml::Element* lane = laneForTrack(entry.second);
            if (!lane) continue;

            Rml::ElementPtr preview = document_->CreateElement("div");
            preview->SetClass("clip", true);
            preview->SetClass("recording", true);
            Rml::Element* previewRaw = preview.get();

            Rml::ElementPtr label = document_->CreateElement("span");
            label->SetClass("clip-label", true);
            label->SetInnerRML("REC");
            previewRaw->AppendChild(std::move(label));

            AudioRecordPreview recordPreview;
            recordPreview.track = entry.second;
            recordPreview.channel = entry.first;
            recordPreview.element = previewRaw;
            audioRecordPreviews_.push_back(std::move(recordPreview));
            lane->AppendChild(std::move(preview));
        }
        return;
    }

    if (recordingClipElement_) return;
    Rml::Element* lane = laneForTrack(recordingTrack_);
    if (!lane) return;

    Rml::ElementPtr preview = document_->CreateElement("div");
    preview->SetClass("clip", true);
    preview->SetClass("midi", true);
    preview->SetClass("recording", true);
    Rml::Element* previewRaw = preview.get();

    Rml::ElementPtr label = document_->CreateElement("span");
    label->SetClass("clip-label", true);
    label->SetInnerRML("REC");
    previewRaw->AppendChild(std::move(label));

    recordingClipElement_ = previewRaw;
    lane->AppendChild(std::move(preview));
}

void App::ensureRecordingAutomationRow() {
    if (recordingAutoStrip_) return;
    const Track* track = project_.findTrack(recordingTrack_);
    Rml::Element* laneContent = laneForTrack(recordingTrack_);
    if (!track || !laneContent) return;
    Rml::Element* lane = laneContent->GetParentNode();
    if (!lane) return;

    // Reuse the existing Pitch Bend row if the track already has one, so the
    // take lands on the same line as previous pitch recordings.
    const std::string rowId = "autorow:" + std::to_string(recordingTrack_) + ":pitch";
    Rml::Element* rowRaw = document_->GetElementById(rowId);
    if (!rowRaw) {
        Rml::ElementPtr row = buildAutomationRow(*track);
        row->SetId(rowId);
        rowRaw = row.get();
        lane->AppendChild(std::move(row));
    }

    Rml::ElementPtr strip = document_->CreateElement("div");
    strip->SetClass("auto-clip", true);
    strip->SetClass("recording", true);
    strip->SetProperty("left", px(beatToX(recordingStartBeat_)));
    strip->SetProperty("width", px(1.0));
    Rml::Element* stripRaw = strip.get();

    Rml::ElementPtr label = document_->CreateElement("span");
    label->SetClass("auto-label", true);
    label->SetInnerRML("Pitch Bend");
    stripRaw->AppendChild(std::move(label));

    rowRaw->AppendChild(std::move(strip));
    recordingAutoRow_ = rowRaw;
    recordingAutoStrip_ = stripRaw;
    recordingPitchDrawn_ = 0;
}

Rml::Element* App::appendRecordingNote(int pitch, double start_beat, double length_beats) {
    if (!recordingClipElement_) return nullptr;

    Rml::ElementPtr note = document_->CreateElement("div");
    note->SetClass("clip-note", true);
    note->SetProperty("left", px(beatToX(start_beat) - beatToX(recordingStartBeat_)));
    note->SetProperty(
        "width", px(std::max(2.0, beatToX(start_beat + length_beats) - beatToX(start_beat))));
    const double pitchT = std::clamp((pitch - 36.0) / (84.0 - 36.0), 0.0, 1.0);
    note->SetProperty("top", pct((1.0 - pitchT) * 78.0 + 6.0));

    Rml::Element* raw = note.get();
    recordingClipElement_->AppendChild(std::move(note));
    return raw;
}

void App::stopRecording() {
    if (!recording_) return;

    // Cancelling during the count-in pre-roll produces no clip.
    if (countInActive_) {
        const TrackId track = recordingTrack_;
        countInActive_ = false;
        recording_ = false;
        recordingAudio_ = false;
        recordingCountIn_ = false;
        recordingTrack_ = 0;
        recordingNotes_.clear();
        recordingPitch_.clear();
        activeNotes_.clear();
        recordingActiveElements_.clear();
        recordingClipElement_ = nullptr;
        recordingAutoRow_ = nullptr;
        recordingAutoStrip_ = nullptr;
        recordingPitchDrawn_ = 0;
        recordingWaveElements_.clear();
        recordingWaveDisplay_.clear();
        recordingWaveScale_ = 0.0f;
        audioRecordPreviews_.clear();
        if (Rml::Element* button = document_->GetElementById("record:" + std::to_string(track))) {
            button->SetClass("active", false);
        }
        return;
    }

    if (recordingAudio_) {
        auto data = engine_.finishAudioRecording();
        const double beat = project_.transport().positionBeats.load();
        // Without a count-in the input opened as play was pressed, so the take
        // starts with the engine's pre-roll (captured before the transport
        // moved); skip it so the audio lands where it was played.
        const double skipSeconds = (recordingStartedPlayback_ && !recordingCountIn_)
                                       ? engine_.lastPrerollSeconds()
                                       : 0.0;
        const std::vector<std::pair<int, TrackId>> plan = audioRecordPlan();
        if (data && data->frameCount() > 0 && beat - recordingStartBeat_ >= 0.05) {
            const double lengthBeats = std::max(0.25, beat - recordingStartBeat_);
            if (plan.empty()) {
                // No channels are routed: keep the whole take on the armed track.
                Clip clip;
                clip.type = ClipType::Audio;
                clip.name = "Audio";
                clip.source = engine_.storeRecordedAudio(data);
                clip.startBeats = recordingStartBeat_;
                clip.offsetSeconds = skipSeconds;
                clip.lengthBeats = lengthBeats;
                auto command =
                    std::make_unique<AddClipCommand>(recordingTrack_, clip, "Record Audio");
                AddClipCommand* raw = command.get();
                undo_.perform(std::move(command));
                selectTrack(recordingTrack_);
                selectedClip_ = raw->clipId();
            } else {
                const int channels = std::max(1, data->channels);
                const std::size_t frames = data->frameCount();
                auto compound = std::make_unique<CompoundCommand>("Record Audio");
                TrackId firstTrack = 0;
                AddClipCommand* firstClip = nullptr;
                for (const auto& entry : plan) {
                    const int channel = entry.first;
                    if (channel < 0 || channel >= channels) continue;
                    auto mono = std::make_shared<AudioClipData>();
                    mono->sampleRate = data->sampleRate;
                    mono->channels = 1;
                    mono->samples.resize(frames);
                    for (std::size_t frame = 0; frame < frames; ++frame) {
                        mono->samples[frame] =
                            data->samples[frame * static_cast<std::size_t>(channels) +
                                          static_cast<std::size_t>(channel)];
                    }
                    Clip clip;
                    clip.type = ClipType::Audio;
                    clip.name =
                        plan.size() > 1 ? ("Audio " + std::to_string(channel + 1)) : "Audio";
                    clip.source = engine_.storeRecordedAudio(std::move(mono));
                    clip.startBeats = recordingStartBeat_;
                    clip.offsetSeconds = skipSeconds;
                    clip.lengthBeats = lengthBeats;
                    auto command =
                        std::make_unique<AddClipCommand>(entry.second, clip, "Record Audio");
                    if (!firstClip) {
                        firstClip = command.get();
                        firstTrack = entry.second;
                    }
                    compound->add(std::move(command));
                }
                undo_.perform(std::move(compound));
                if (firstClip) {
                    selectTrack(firstTrack);
                    selectedClip_ = firstClip->clipId();
                }
            }
        }
        if (Rml::Element* button =
                document_->GetElementById("record:" + std::to_string(recordingTrack_))) {
            button->SetClass("active", false);
        }
        recording_ = false;
        recordingAudio_ = false;
        recordingCountIn_ = false;
        recordingTrack_ = 0;
        recordingClipElement_ = nullptr;
        recordingAutoRow_ = nullptr;
        recordingAutoStrip_ = nullptr;
        recordingPitchDrawn_ = 0;
        recordingWaveElements_.clear();
        recordingWaveDisplay_.clear();
        recordingWaveScale_ = 0.0f;
        audioRecordPreviews_.clear();
        return;
    }

    const double beat = project_.transport().positionBeats.load();
    for (auto& entry : activeNotes_) {
        MidiNote note;
        note.id = project_.allocId();
        note.pitch = entry.first;
        note.startBeats = entry.second.first;
        note.lengthBeats = std::max(0.05, beat - entry.second.first);
        note.velocity = entry.second.second;
        recordingNotes_.push_back(note);
    }
    activeNotes_.clear();

    // Instrument takes capture during the count-in. If nothing was actually
    // played before the downbeat, drop the silent count-in so the clip starts
    // where recording was armed; otherwise keep the early notes.
    double clipStart = recordingStartBeat_;
    if (recordingCountIn_ && !recordingPlayedDuringCountIn()) clipStart = countInEndBeat_;

    double end = beat;
    for (const MidiNote& note : recordingNotes_) {
        end = std::max(end, note.startBeats + note.lengthBeats);
    }

    const TrackId track = recordingTrack_;
    auto compound = std::make_unique<CompoundCommand>("Record MIDI");
    int commands = 0;
    AddClipCommand* rawClip = nullptr;

    if (end - clipStart >= 0.05) {
        Clip clip;
        clip.type = ClipType::Midi;
        clip.name = "MIDI";
        clip.startBeats = clipStart;
        clip.lengthBeats = std::max(0.25, end - clipStart);
        clip.notes = recordingNotes_;
        for (MidiNote& note : clip.notes) note.startBeats -= clipStart;

        auto clipCommand = std::make_unique<AddClipCommand>(track, clip, "Record MIDI");
        rawClip = clipCommand.get();
        compound->add(std::move(clipCommand));
        ++commands;
    }

    if (!recordingPitch_.empty()) {
        // Record as a fresh clip covering the take; a later clip overrides an
        // earlier one over the same beats, so this overwrites the old section.
        AutomationClip lane;
        lane.target = AutomationTarget::PitchBend;
        lane.name = "Pitch Bend";
        lane.points = recordingPitch_;
        normalizeAutomationPoints(lane.points);
        double laneEnd = end;
        lane.startBeats = clipStart;
        if (!lane.points.empty()) {
            lane.startBeats = std::min(lane.startBeats, lane.points.front().beat);
            laneEnd = std::max(laneEnd, lane.points.back().beat);
        }
        lane.lengthBeats = std::max(0.25, laneEnd - lane.startBeats);
        compound->add(
            std::make_unique<AddAutomationClipCommand>(track, lane, "Record pitch bend"));
        ++commands;
    }

    if (commands > 0) {
        undo_.perform(std::move(compound));
        selectTrack(track);
        if (rawClip) selectedClip_ = rawClip->clipId();
    }

    if (Rml::Element* button =
            document_->GetElementById("record:" + std::to_string(recordingTrack_))) {
        button->SetClass("active", false);
    }

    recording_ = false;
    recordingCountIn_ = false;
    recordingTrack_ = 0;
    recordingNotes_.clear();
    recordingPitch_.clear();
    recordingActiveElements_.clear();
    recordingClipElement_ = nullptr;
    recordingAutoRow_ = nullptr;
    recordingAutoStrip_ = nullptr;
    recordingPitchDrawn_ = 0;
    recordingWaveElements_.clear();
    recordingWaveDisplay_.clear();
    recordingWaveScale_ = 0.0f;
    audioRecordPreviews_.clear();
}

void App::pollMidiInput() {
    MidiEvent buffer[64];
    const int count = engine_.pollMidi(buffer, 64);
    for (int i = 0; i < count; ++i) {
        recordMidiEvent(buffer[i]);
    }
}

void App::recordMidiEvent(const MidiEvent& event) {
    if (!recording_ || recordingAudio_ || recordingTrack_ == 0) return;

    // Pitch bend is captured into a Pitch Bend automation lane; other CC is
    // live-only for now.
    if (event.type == MidiEvent::Type::PitchBend) {
        const double beat = project_.transport().positionBeats.load();
        const float value = static_cast<float>(event.value) / 16383.0f * 2.0f - 1.0f;
        recordingPitch_.push_back({beat, value});
        return;
    }
    if (event.type == MidiEvent::Type::ControlChange) {
        return;
    }

    const double beat = project_.transport().positionBeats.load();
    if (event.type == MidiEvent::Type::NoteOn && event.velocity > 0.0f) {
        activeNotes_[event.pitch] = {beat, event.velocity};
        recordingActiveElements_[event.pitch] = appendRecordingNote(event.pitch, beat, 0.02);
        return;
    }

    const auto it = activeNotes_.find(event.pitch);
    if (it == activeNotes_.end()) return;

    MidiNote note;
    note.id = project_.allocId();
    note.pitch = event.pitch;
    note.startBeats = it->second.first;
    note.lengthBeats = std::max(0.05, beat - it->second.first);
    note.velocity = it->second.second;
    recordingNotes_.push_back(note);

    const auto element = recordingActiveElements_.find(event.pitch);
    if (element != recordingActiveElements_.end()) {
        if (element->second) {
            element->second->SetProperty(
                "width", px(std::max(2.0, beatToX(note.startBeats + note.lengthBeats) -
                                              beatToX(note.startBeats))));
        }
        recordingActiveElements_.erase(element);
    } else {
        appendRecordingNote(event.pitch, note.startBeats, note.lengthBeats);
    }

    activeNotes_.erase(it);
}

void App::keyboardNoteOn(int pitch) {
    if (activeKeyboardPitches_.count(pitch)) return;
    activeKeyboardPitches_.insert(pitch);

    MidiEvent event;
    event.type = MidiEvent::Type::NoteOn;
    event.pitch = pitch;
    event.velocity = 0.8f;
    engine_.queueLocalMidi(event);
    recordMidiEvent(event);

    if (Rml::Element* key = document_->GetElementById("key:" + std::to_string(pitch))) {
        key->SetClass("pressed", true);
    }
}

void App::keyboardNoteOff(int pitch) {
    if (!activeKeyboardPitches_.count(pitch)) return;
    activeKeyboardPitches_.erase(pitch);

    MidiEvent event;
    event.type = MidiEvent::Type::NoteOff;
    event.pitch = pitch;
    event.velocity = 0.0f;
    engine_.queueLocalMidi(event);
    recordMidiEvent(event);

    if (Rml::Element* key = document_->GetElementById("key:" + std::to_string(pitch))) {
        key->SetClass("pressed", false);
    }
}

void App::releaseKeyboardNotes() {
    keyboardDragging_ = false;
    keyboardDragPitch_ = -1;
    qwertyHeld_.clear();
    std::vector<int> pitches(activeKeyboardPitches_.begin(), activeKeyboardPitches_.end());
    for (int pitch : pitches) {
        keyboardNoteOff(pitch);
    }
}

void App::dragKeyboardTo(Rml::Element* target) {
    int pitch = -1;
    if (target && target->GetId().rfind("key:", 0) == 0) {
        try {
            pitch = std::stoi(target->GetId().substr(4));
        } catch (...) {
        }
    }
    if (pitch == keyboardDragPitch_) return;
    if (keyboardDragPitch_ >= 0 && !qwertyHolds(keyboardDragPitch_)) {
        keyboardNoteOff(keyboardDragPitch_);
    }
    keyboardDragPitch_ = pitch;
    if (pitch >= 0) keyboardNoteOn(pitch);
}

void App::releaseKeyboardDrag() {
    keyboardDragging_ = false;
    if (keyboardDragPitch_ >= 0 && !qwertyHolds(keyboardDragPitch_)) {
        keyboardNoteOff(keyboardDragPitch_);
    }
    keyboardDragPitch_ = -1;
}

bool App::qwertyHolds(int pitch) const {
    for (const auto& entry : qwertyHeld_) {
        if (entry.second == pitch) return true;
    }
    return false;
}

bool App::handleQwertyKey(int glfw_key, int action, int mods) {
    if (action == GLFW_RELEASE) {
        auto it = qwertyHeld_.find(glfw_key);
        if (it == qwertyHeld_.end()) return false;
        const int pitch = it->second;
        qwertyHeld_.erase(it);
        if (!qwertyHolds(pitch) && pitch != keyboardDragPitch_) keyboardNoteOff(pitch);
        return true;
    }
    if (!qwertyCapture_) return false;
    if (glfw_key == GLFW_KEY_ESCAPE) {
        if (action == GLFW_PRESS) setQwertyCapture(false);
        return true;
    }
    // Leave modifier shortcuts (save, undo, copy...) to the normal handlers.
    if (mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER | GLFW_MOD_ALT)) return false;
    if (glfw_key == GLFW_KEY_TAB) {
        if (action == GLFW_PRESS) shiftQwertyOctave((mods & GLFW_MOD_SHIFT) ? -1 : 1);
        return true;
    }
    const int pitch = qwertyPitch(glfw_key, qwertyOctave_);
    if (pitch < 0) return false;
    if (action == GLFW_PRESS && !qwertyHeld_.count(glfw_key)) {
        qwertyHeld_[glfw_key] = pitch;
        keyboardNoteOn(pitch);
    }
    return true;  // swallow auto-repeat too
}

void App::setQwertyCapture(bool on) {
    if (on == qwertyCapture_) return;
    qwertyCapture_ = on;
    if (!on) {
        const std::map<int, int> held = std::move(qwertyHeld_);
        qwertyHeld_.clear();
        for (const auto& entry : held) {
            if (!qwertyHolds(entry.second) && entry.second != keyboardDragPitch_) {
                keyboardNoteOff(entry.second);
            }
        }
    }
    if (keyboardWindow_) keyboardWindow_->SetClass("capturing", on);
    updateKeyboardStatus();
}

void App::shiftQwertyOctave(int delta) {
    const int next = std::clamp(qwertyOctave_ + delta, kQwertyMinOctave, kQwertyMaxOctave);
    if (next == qwertyOctave_) return;
    qwertyOctave_ = next;
    for (int pitch = kKeyboardLowNote; pitch <= kKeyboardHighNote; ++pitch) {
        Rml::Element* key = document_->GetElementById("key:" + std::to_string(pitch));
        if (!key) continue;
        while (Rml::Element* child = key->GetFirstChild()) key->RemoveChild(child);
        appendKeyLabel(key, pitch);
    }
    updateKeyboardStatus();
}

void App::updateKeyboardStatus() {
    if (!keyboardStatus_) return;
    if (!qwertyCapture_) {
        keyboardStatus_->SetInnerRML("Click the keyboard to play it with your computer keys.");
        return;
    }
    const std::string octave =
        qwertyOctave_ == 0 ? "0" : (qwertyOctave_ > 0 ? "+" : "") + std::to_string(qwertyOctave_);
    keyboardStatus_->SetInnerRML("Computer keys on, octave " + octave +
                                 ". Tab / Shift+Tab to shift, Esc or click elsewhere to stop.");
}

void App::toggleKeyboard() {
    keyboardVisible_ = !keyboardVisible_;
    if (keyboardWindow_) keyboardWindow_->SetClass("hidden", !keyboardVisible_);
    if (!keyboardVisible_) {
        setQwertyCapture(false);
        releaseKeyboardNotes();
    }
}

void App::appendKeyLabel(Rml::Element* key, int pitch) {
    const std::string text = qwertyLabel(pitch, qwertyOctave_);
    if (text.empty()) return;
    Rml::ElementPtr label = document_->CreateElement("div");
    label->SetClass("key-label", true);
    label->SetInnerRML(text);
    key->AppendChild(std::move(label));
}

void App::buildKeyboard() {
    if (!keyboardKeys_) return;
    keyboardKeys_->SetInnerRML("");

    constexpr int lowNote = kKeyboardLowNote;
    constexpr int highNote = kKeyboardHighNote;
    const double keyWidth = 24.0 * uiScale_;

    int whiteIndex = 0;
    for (int pitch = lowNote; pitch <= highNote; ++pitch) {
        if (isBlackKey(pitch)) continue;
        Rml::ElementPtr key = document_->CreateElement("div");
        key->SetClass("key", true);
        key->SetClass("white", true);
        key->SetId("key:" + std::to_string(pitch));
        key->SetProperty("left", px(whiteIndex * keyWidth));
        key->SetProperty("width", px(keyWidth));
        key->AddEventListener("mousedown", this);
        appendKeyLabel(key.get(), pitch);
        keyboardKeys_->AppendChild(std::move(key));
        ++whiteIndex;
    }

    const int whiteCount = whiteIndex;
    whiteIndex = 0;
    for (int pitch = lowNote; pitch <= highNote; ++pitch) {
        if (!isBlackKey(pitch)) {
            ++whiteIndex;
            continue;
        }
        Rml::ElementPtr key = document_->CreateElement("div");
        key->SetClass("key", true);
        key->SetClass("black", true);
        key->SetId("key:" + std::to_string(pitch));
        key->SetProperty("left", px(whiteIndex * keyWidth - keyWidth * 0.3));
        key->SetProperty("width", px(keyWidth * 0.6));
        key->AddEventListener("mousedown", this);
        appendKeyLabel(key.get(), pitch);
        keyboardKeys_->AppendChild(std::move(key));
    }

    keyboardKeys_->SetProperty("width", px(whiteCount * keyWidth));
    // Centre the window: half the keys plus the window's 8dp padding and 1dp border.
    updateKeyboardStatus();
    if (keyboardWindow_) {
        keyboardWindow_->SetProperty("margin-left",
                                     px(-(whiteCount * keyWidth / 2.0 + 9.0 * uiScale_)));
    }
}

void App::toggleMix() {
    mixVisible_ = !mixVisible_;
    if (mixWindow_) mixWindow_->SetClass("hidden", !mixVisible_);
    if (mixVisible_) buildMixWindow();
}

void App::closeMix() {
    mixVisible_ = false;
    if (mixWindow_) mixWindow_->SetClass("hidden", true);
}

void App::buildMixWindow() {
    if (!mixList_) return;
    mixList_->SetInnerRML("");

    for (const Track& track : project_.tracks()) {
        Rml::ElementPtr row = document_->CreateElement("div");
        row->SetClass("mix-row", true);

        Rml::ElementPtr name = document_->CreateElement("span");
        name->SetClass("mix-name", true);
        name->SetInnerRML(track.name);
        row->AppendChild(std::move(name));

        auto makeFlag = [&](const char* cls, const char* prefix, ParamId param,
                            const char* label) {
            Rml::ElementPtr btn = document_->CreateElement("span");
            btn->SetClass("ms-btn", true);
            btn->SetClass(cls, true);
            btn->SetId(std::string(prefix) + std::to_string(track.id));
            btn->SetInnerRML(label);
            if (project_.params().value(param) > 0.5f) btn->SetClass("active", true);
            btn->AddEventListener("mousedown", this);
            return btn;
        };
        row->AppendChild(makeFlag("mute", "mixmute:", track.muteParam, "M"));
        row->AppendChild(makeFlag("solo", "mixsolo:", track.soloParam, "S"));

        Rml::ElementPtr arrow = document_->CreateElement("span");
        arrow->SetClass("mix-arrow", true);
        arrow->SetInnerRML("&gt;");
        row->AppendChild(std::move(arrow));

        Rml::ElementPtr select = document_->CreateElement("select");
        select->SetClass("mix-out", true);
        select->SetId("mixout:" + std::to_string(track.id));
        select->AddEventListener("change", this);

        int selected = 0;
        int index = 0;
        if (auto* combo = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(select.get())) {
            combo->Add("Master", std::to_string(kMasterTrackId));
            if (track.output == kMasterTrackId) selected = index;
            ++index;
            for (const Track& other : project_.tracks()) {
                if (other.id == track.id) continue;
                if (!project_.canRoute(track.id, other.id)) continue;
                combo->Add(other.name, std::to_string(other.id));
                if (track.output == other.id) selected = index;
                ++index;
            }
            combo->SetSelection(selected);
        }

        row->AppendChild(std::move(select));
        mixList_->AppendChild(std::move(row));
    }

    Rml::ElementPtr masterRow = document_->CreateElement("div");
    masterRow->SetClass("mix-row", true);
    masterRow->SetClass("mix-master", true);
    Rml::ElementPtr masterName = document_->CreateElement("span");
    masterName->SetClass("mix-name", true);
    masterName->SetInnerRML("Master");
    masterRow->AppendChild(std::move(masterName));
    Rml::ElementPtr masterOut = document_->CreateElement("span");
    masterOut->SetClass("mix-arrow", true);
    masterOut->SetInnerRML("&gt; Audio Out");
    masterRow->AppendChild(std::move(masterOut));
    mixList_->AppendChild(std::move(masterRow));
}

void App::toggleAudioRoute() {
    routeVisible_ = !routeVisible_;
    if (routeVisible_) {
        routeChannelCount_ = engine_.audioInputChannelCount();
        if (routeChannelCount_ <= 0) routeChannelCount_ = 2;
        if (routeChannelCount_ > 64) routeChannelCount_ = 64;
    }
    if (routeWindow_) routeWindow_->SetClass("hidden", !routeVisible_);
    if (routeVisible_) buildAudioRouteWindow();
}

void App::closeAudioRoute() {
    routeVisible_ = false;
    if (routeWindow_) routeWindow_->SetClass("hidden", true);
}

void App::buildAudioRouteWindow() {
    if (!routeList_) return;
    routeList_->SetInnerRML("");

    const int channels = std::clamp(routeChannelCount_, 1, 64);

    for (int channel = 0; channel < channels; ++channel) {
        Rml::ElementPtr row = document_->CreateElement("div");
        row->SetClass("route-row", true);

        Rml::ElementPtr label = document_->CreateElement("span");
        label->SetClass("route-channel", true);
        label->SetInnerRML("Input " + std::to_string(channel + 1));
        row->AppendChild(std::move(label));

        Rml::ElementPtr select = document_->CreateElement("select");
        select->SetClass("route-out", true);
        select->SetId("route:" + std::to_string(channel));
        select->AddEventListener("change", this);

        const TrackId current = project_.audioInputRoute(channel);
        int selected = 0;
        int index = 0;
        if (auto* combo = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(select.get())) {
            combo->Add("None", "0");
            ++index;
            for (const Track& track : project_.tracks()) {
                combo->Add(track.name, std::to_string(track.id));
                if (track.id == current) selected = index;
                ++index;
            }
            combo->SetSelection(selected);
        }

        row->AppendChild(std::move(select));
        routeList_->AppendChild(std::move(row));
    }
}

std::string App::automationValueText(TrackId track_id, const AutomationClip& clip,
                                     float value) const {
    char buffer[64];
    if (clip.target == AutomationTarget::PitchBend) {
        std::snprintf(buffer, sizeof(buffer), "Bend %+.2f", value);
        return buffer;
    }
    const Track* track = project_.findTrack(track_id);
    if (track && clip.param == track->volumeParam) {
        if (value <= 0.0001f) return "-inf dB";
        std::snprintf(buffer, sizeof(buffer), "%.1f dB", 20.0 * std::log10(value));
        return buffer;
    }
    if (track && clip.param == track->panParam) {
        const int amount = static_cast<int>(std::lround(std::fabs(value) * 100.0f));
        if (amount == 0) return "C";
        std::snprintf(buffer, sizeof(buffer), "%c %d", value < 0.0f ? 'L' : 'R', amount);
        return buffer;
    }
    if (track) {
        std::uint32_t pluginParamId = 0;
        if (const PluginSlot* slot = findPluginParamOwner(*track, clip.param, &pluginParamId)) {
            std::string text;
            if (engine_.pluginParameterText(slot->id, pluginParamId, value, text)) {
                std::string escaped;
                for (char c : text) {
                    if (c == '<') escaped += "&lt;";
                    else if (c == '>') escaped += "&gt;";
                    else if (c == '&') escaped += "&amp;";
                    else escaped += c;
                }
                return escaped;
            }
        }
    }
    std::snprintf(buffer, sizeof(buffer), "%d%%", static_cast<int>(std::lround(value * 100.0f)));
    return buffer;
}

void App::autoTargetRange(const AutomationClip& clip, float& min_value, float& max_value) const {
    if (clip.target == AutomationTarget::PitchBend) {
        min_value = -1.0f;
        max_value = 1.0f;
        return;
    }
    const Param* param = project_.params().find(clip.param);
    if (param) {
        min_value = param->range.min;
        max_value = param->range.max;
    } else {
        min_value = 0.0f;
        max_value = 1.0f;
    }
}

void App::renderAutomationCurve(Rml::Element* container, const AutomationClip& clip,
                                double height, float min_value, float max_value) {
    if (height <= 0.0 || max_value <= min_value) return;
    // The timeline is linear in time, not beats, so map each x back through the
    // tempo map; a tempo change inside the strip bends the beat spacing.
    const double originX = beatToX(clip.startBeats);
    const double width = std::max(0.0, beatToX(clip.startBeats + clip.lengthBeats) - originX);
    if (width <= 0.0) return;
    const float span = max_value - min_value;

    auto yFor = [&](float value) {
        const float t = std::clamp((value - min_value) / span, 0.0f, 1.0f);
        return static_cast<double>(static_cast<float>(height) * (1.0f - t));
    };

    // Polyline sampled across the strip, matching the live recording line.
    // Bound the segment count so a long/zoomed strip cannot flood the DOM.
    constexpr double kMinStep = 3.0;
    constexpr double kMaxSegments = 256.0;
    const double kStep = std::max(kMinStep, width / kMaxSegments);
    double prevX = 0.0;
    double prevY = yFor(evaluateAutomation(clip.points, clip.startBeats, min_value));
    for (double x = kStep; x <= width + 1e-6; x += kStep) {
        const double beat = xToBeat(originX + x);
        const double y = yFor(evaluateAutomation(clip.points, beat, min_value));
        const double dx = x - prevX;
        const double dy = y - prevY;
        const double len = std::sqrt(dx * dx + dy * dy);
        if (len >= 0.5) {
            const double angle = std::atan2(dy, dx) * 180.0 / 3.14159265358979323846;
            Rml::ElementPtr seg = document_->CreateElement("div");
            seg->SetClass("auto-seg", true);
            seg->SetProperty("left", px(prevX));
            seg->SetProperty("top", px(prevY - 1.0));
            seg->SetProperty("width", px(len));
            seg->SetProperty("transform", "rotate(" + std::to_string(angle) + "deg)");
            container->AppendChild(std::move(seg));
        }
        prevX = x;
        prevY = y;
    }
}

Rml::ElementPtr App::buildAutomationRow(const Track& track) {
    Rml::ElementPtr row = document_->CreateElement("div");
    row->SetClass("auto-row", true);
    if (timelineContentWidth_ > 0.0) row->SetProperty("width", px(timelineContentWidth_));
    autoRowElements_.push_back(row.get());
    return row;
}

void App::appendAutomationRows(Rml::Element* lane, const Track& track) {
    // Clips sharing a target (e.g. duplicates) share a row and sit side by side
    // in time.
    std::vector<std::vector<const AutomationClip*>> groups;
    for (const AutomationClip& laneClip : track.automation) {
        std::vector<const AutomationClip*>* found = nullptr;
        for (std::vector<const AutomationClip*>& group : groups) {
            const AutomationClip& head = *group.front();
            if (head.target == laneClip.target && head.param == laneClip.param &&
                head.channel == laneClip.channel) {
                found = &group;
                break;
            }
        }
        if (found) {
            found->push_back(&laneClip);
        } else {
            groups.push_back({&laneClip});
        }
    }
    for (std::vector<const AutomationClip*>& group : groups) {
        Rml::ElementPtr autoRow = buildAutomationRow(track);
        autoRow->SetId("autorow:" + std::to_string(track.id) + ":" +
                       (group.front()->target == AutomationTarget::PitchBend
                            ? std::string("pitch")
                            : "param:" + std::to_string(group.front()->param)));
        for (const AutomationClip* laneClip : group) {
            appendAutomationStrip(autoRow.get(), track, *laneClip);
        }
        lane->AppendChild(std::move(autoRow));
    }
}

std::vector<const Track*> App::timelineTracks() const {
    std::vector<const Track*> all;
    all.reserve(project_.tracks().size() + 1);
    all.push_back(&project_.master());
    for (const Track& track : project_.tracks()) all.push_back(&track);
    return all;
}

void App::appendAutomationStrip(Rml::Element* row, const Track& track, const AutomationClip& clip) {
    Rml::ElementPtr strip = document_->CreateElement("div");
    strip->SetClass("auto-clip", true);
    if (isAutomationSelected(clip.id)) {
        strip->SetClass("selected", true);
    }
    strip->SetId(makeAutomationId(track.id, clip.id));
    strip->SetProperty("left", px(beatToX(clip.startBeats)));
    strip->SetProperty(
        "width", px(beatToX(clip.startBeats + clip.lengthBeats) - beatToX(clip.startBeats)));
    strip->AddEventListener("mousedown", this);
    strip->AddEventListener("dblclick", this);
    Rml::Element* stripRaw = strip.get();

    float minv = 0.0f;
    float maxv = 1.0f;
    autoTargetRange(clip, minv, maxv);
    Rml::ElementPtr curve = document_->CreateElement("div");
    curve->SetProperty("position", "absolute");
    curve->SetProperty("left", "0");
    curve->SetProperty("top", "0");
    curve->SetProperty("width", "100%");
    curve->SetProperty("height", "100%");
    renderAutomationCurve(curve.get(), clip, 40.0, minv, maxv);
    stripRaw->AppendChild(std::move(curve));

    Rml::ElementPtr label = document_->CreateElement("span");
    label->SetClass("auto-label", true);
    label->SetInnerRML(clip.name);
    stripRaw->AppendChild(std::move(label));

    Rml::ElementPtr left = document_->CreateElement("div");
    left->SetClass("auto-handle", true);
    left->SetClass("left", true);
    left->SetId("autol:" + std::to_string(track.id) + ":" + std::to_string(clip.id));
    left->AddEventListener("mousedown", this);
    stripRaw->AppendChild(std::move(left));

    Rml::ElementPtr right = document_->CreateElement("div");
    right->SetClass("auto-handle", true);
    right->SetClass("right", true);
    right->SetId("autor:" + std::to_string(track.id) + ":" + std::to_string(clip.id));
    right->AddEventListener("mousedown", this);
    stripRaw->AppendChild(std::move(right));

    row->AppendChild(std::move(strip));
}

void App::openAutomationPicker(TrackId track_id) {
    if (!project_.findTrack(track_id)) return;
    autoPickerTrack_ = track_id;
    autoVisible_ = true;
    model_.auto_filter.clear();
    lastAutoFilter_.clear();
    model_handle_.DirtyVariable("auto_filter");
    buildAutomationPicker();
    if (autoWindow_) autoWindow_->SetClass("hidden", false);
}

void App::closeAutomationPicker() {
    autoVisible_ = false;
    if (autoWindow_) autoWindow_->SetClass("hidden", true);
}

void App::buildAutomationPicker() {
    if (!autoList_) return;
    autoList_->SetInnerRML("");
    const Track* track = project_.findTrack(autoPickerTrack_);
    if (!track) return;

    auto lower = [](const std::string& text) {
        std::string out;
        for (char c : text) out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        return out;
    };
    const std::string filter = lower(model_.auto_filter);
    auto matches = [&](const std::string& text) {
        return filter.empty() || lower(text).find(filter) != std::string::npos;
    };
    auto escape = [](const std::string& text) {
        std::string out;
        for (char c : text) {
            if (c == '&') out += "&amp;";
            else if (c == '<') out += "&lt;";
            else if (c == '>') out += "&gt;";
            else out += c;
        }
        return out;
    };
    auto addRow = [&](const char* cls, const std::string& text) {
        Rml::ElementPtr row = document_->CreateElement("div");
        row->SetClass(cls, true);
        row->SetInnerRML(escape(text));
        autoList_->AppendChild(std::move(row));
    };
    auto addItem = [&](const std::string& label, const std::string& id, bool exists) {
        Rml::ElementPtr item = document_->CreateElement("div");
        item->SetClass("auto-item", true);
        if (exists) item->SetClass("exists", true);
        item->SetId(id);
        item->SetInnerRML(escape(label) + (exists ? "  (added)" : ""));
        item->AddEventListener("mousedown", this);
        autoList_->AppendChild(std::move(item));
    };
    bool anything = false;

    // "Learn": the parameter most recently moved in one of this track's plugin
    // windows, so you can wiggle a knob and add it in one click.
    if (filter.empty()) {
        const PluginSlot* touchedSlot = nullptr;
        std::uint32_t touchedParam = 0;
        std::uint64_t bestSerial = 0;
        auto consider = [&](const PluginSlot& slot) {
            std::uint32_t paramId = 0;
            std::uint64_t serial = 0;
            if (engine_.pluginLastTouched(slot.id, paramId, serial) && serial > bestSerial) {
                bestSerial = serial;
                touchedSlot = &slot;
                touchedParam = paramId;
            }
        };
        if (track->instrument) consider(*track->instrument);
        for (const PluginSlot& slot : track->inserts) consider(slot);
        if (touchedSlot) {
            for (const PluginParamInfo& param : engine_.pluginParameters(touchedSlot->id)) {
                if (param.id != touchedParam) continue;
                addRow("auto-section", "Last touched");
                bool exists = false;
                for (const PluginParamBinding& binding : touchedSlot->paramBindings) {
                    if (binding.pluginParamId == param.id) {
                        exists = project_.findAutomation(track->id, AutomationTarget::Param,
                                                         binding.param) != nullptr;
                    }
                }
                addItem(touchedSlot->name + ": " + param.name,
                        "autoplug:" + std::to_string(touchedSlot->id) + ":" +
                            std::to_string(param.id),
                        exists);
                anything = true;
                break;
            }
        }
    }

    {
        const Param* volume = project_.params().find(track->volumeParam);
        const Param* pan = project_.params().find(track->panParam);
        const bool showVolume = volume && matches(volume->name);
        const bool showPan = pan && matches(pan->name);
        const bool showPitch = track->id != kMasterTrackId && matches("Pitch Bend");
        if (showVolume || showPan || showPitch) {
            addRow("auto-section", "Track");
            anything = true;
        }
        if (showVolume) {
            const bool exists = project_.findAutomation(track->id, AutomationTarget::Param,
                                                        track->volumeParam) != nullptr;
            addItem(volume->name, "autoparam:" + std::to_string(track->volumeParam), exists);
        }
        if (showPan) {
            const bool exists = project_.findAutomation(track->id, AutomationTarget::Param,
                                                        track->panParam) != nullptr;
            addItem(pan->name, "autoparam:" + std::to_string(track->panParam), exists);
        }
        if (showPitch) {
            const bool exists = project_.findAutomation(track->id, AutomationTarget::PitchBend,
                                                        kInvalidParamId) != nullptr;
            addItem("Pitch Bend", "autopitch:" + std::to_string(track->id), exists);
        }
    }

    // Big synths expose thousands of parameters; cap the rows so the DOM stays
    // light and point at the search box for the rest.
    constexpr int kMaxPluginRows = 300;
    int shown = 0;
    int hidden = 0;
    auto addPlugin = [&](const PluginSlot& slot, const std::string& title) {
        const std::vector<PluginParamInfo> params = engine_.pluginParameters(slot.id);
        const bool slotMatches = matches(slot.name);
        bool header = false;
        for (const PluginParamInfo& param : params) {
            if (!slotMatches && !matches(param.name)) continue;
            if (shown >= kMaxPluginRows) {
                ++hidden;
                continue;
            }
            if (!header) {
                addRow("auto-section", title);
                header = true;
                anything = true;
            }
            bool exists = false;
            for (const PluginParamBinding& binding : slot.paramBindings) {
                if (binding.pluginParamId == param.id) {
                    exists = project_.findAutomation(track->id, AutomationTarget::Param,
                                                     binding.param) != nullptr;
                }
            }
            addItem(param.name,
                    "autoplug:" + std::to_string(slot.id) + ":" + std::to_string(param.id), exists);
            ++shown;
        }
        if (params.empty() && slotMatches) {
            addRow("auto-section", title);
            addRow("auto-note", "No automatable parameters");
            anything = true;
        }
    };
    if (track->instrument) addPlugin(*track->instrument, "Instrument: " + track->instrument->name);
    for (const PluginSlot& slot : track->inserts) addPlugin(slot, "FX: " + slot.name);

    if (hidden > 0) {
        addRow("auto-note", std::to_string(hidden) + " more parameters. Search to narrow the list.");
    }
    if (!anything) addRow("auto-note", "No matching parameters");
}

AutomationClip App::newAutomationClip(float initial) const {
    AutomationClip clip;
    const double start =
        std::floor(std::max(0.0, project_.transport().positionBeats.load()) / 4.0) * 4.0;
    const TimeSignature ts = project_.timeSignatureAt(start);
    clip.startBeats = start;
    clip.lengthBeats = std::max(1.0, ts.numerator * 4.0 / ts.denominator);
    clip.points.push_back({start, initial});
    clip.points.push_back({clip.startBeats + clip.lengthBeats, initial});
    return clip;
}

void App::addPluginAutomation(TrackId track_id, std::uint64_t slot_id, std::uint32_t param_id) {
    const Track* track = project_.findTrack(track_id);
    if (!track) return;
    const PluginSlot* slot = nullptr;
    if (track->instrument && track->instrument->id == slot_id) {
        slot = &*track->instrument;
    } else {
        for (const PluginSlot& insert : track->inserts) {
            if (insert.id == slot_id) slot = &insert;
        }
    }
    if (!slot) return;

    for (const PluginParamBinding& binding : slot->paramBindings) {
        if (binding.pluginParamId == param_id &&
            project_.findAutomation(track_id, AutomationTarget::Param, binding.param)) {
            closeAutomationPicker();
            return;
        }
    }

    std::string paramName = "Parameter " + std::to_string(param_id);
    double value = 0.0;
    for (const PluginParamInfo& info : engine_.pluginParameters(slot_id)) {
        if (info.id == param_id) {
            paramName = info.name;
            value = info.defaultValue;
            break;
        }
    }
    engine_.pluginParameterValue(slot_id, param_id, value);
    const float initial = static_cast<float>(std::clamp(value, 0.0, 1.0));

    AutomationClip clip = newAutomationClip(initial);
    clip.name = slot->name + ": " + paramName;
    undo_.perform(std::make_unique<AddPluginAutomationCommand>(track_id, slot_id, param_id, clip,
                                                               initial, "Add automation"));
    closeAutomationPicker();
    selectTrack(track_id);
}

void App::addAutomationForTarget(TrackId track_id, AutomationTarget target, ParamId param_id) {
    const Track* track = project_.findTrack(track_id);
    if (!track) return;
    if (track_id == kMasterTrackId && target == AutomationTarget::PitchBend) return;

    ParamId param = kInvalidParamId;
    std::string name;
    if (target == AutomationTarget::Param) {
        param = param_id != kInvalidParamId ? param_id : track->volumeParam;
        const Param* p = project_.params().find(param);
        name = p ? p->name : "Automation";
    } else {
        name = "Pitch Bend";
    }
    if (project_.findAutomation(track_id, target, param)) {
        closeAutomationPicker();
        return;
    }

    const float initial = (target == AutomationTarget::Param) ? project_.params().value(param) : 0.0f;
    AutomationClip clip = newAutomationClip(initial);
    clip.target = target;
    clip.param = param;
    clip.name = name;

    undo_.perform(std::make_unique<AddAutomationClipCommand>(track_id, clip, "Add automation"));
    closeAutomationPicker();
    selectTrack(track_id);
}

void App::openAutomationEditor(TrackId track_id, AutomationClipId clip_id) {
    const AutomationClip* clip = project_.findAutomationClip(track_id, clip_id);
    if (!clip) return;
    autoEditTrack_ = track_id;
    autoEditClip_ = clip_id;
    autoDragPoint_ = -1;
    autoPointDragging_ = false;
    if (autoEditorTitle_) autoEditorTitle_->SetInnerRML("Automation - " + clip->name);
    if (autoEditorValue_) autoEditorValue_->SetInnerRML("");
    if (autoEditor_) autoEditor_->SetClass("hidden", false);
    buildAutomationEditor();
}

void App::closeAutomationEditor() {
    autoEditTrack_ = 0;
    autoEditClip_ = 0;
    autoDragPoint_ = -1;
    autoPointDragging_ = false;
    if (autoEditor_) autoEditor_->SetClass("hidden", true);
}

void App::buildAutomationEditor() {
    if (!autoEditorGrid_ || autoEditClip_ == 0) return;
    const AutomationClip* live = project_.findAutomationClip(autoEditTrack_, autoEditClip_);
    if (!live) {
        closeAutomationEditor();
        return;
    }
    const AutomationClip& clip = autoPointDragging_ ? autoEditPreview_ : *live;
    if (autoEditorTitle_) autoEditorTitle_->SetInnerRML("Automation - " + clip.name);

    const float prevLeft = autoEditorScroll_ ? autoEditorScroll_->GetScrollLeft() : 0.0f;
    const float prevTop = autoEditorScroll_ ? autoEditorScroll_->GetScrollTop() : 0.0f;

    autoEditorGrid_->SetInnerRML("");

    const double ppb = autoEditPxPerBeat_;
    const double grid = std::max(0.01, autoEditGridBeats_);
    const double width = std::max(2.0, clip.lengthBeats) * ppb;
    const double height = 420.0 * uiScale_;
    autoEditorGrid_->SetProperty("width", px(width));
    autoEditorGrid_->SetProperty("height", px(height));

    const auto barMarks =
        collectBarMarks(clip.startBeats, clip.startBeats + clip.lengthBeats);

    if (autoEditorRulerContent_) {
        autoEditorRulerContent_->SetInnerRML("");
        autoEditorRulerContent_->SetProperty("width", px(width));
        for (const auto& mark : barMarks) {
            const double local = mark.first - clip.startBeats;
            Rml::ElementPtr label = document_->CreateElement("div");
            label->SetClass("ae-bar-label", true);
            label->SetProperty("left", px(local * ppb + 3));
            label->SetInnerRML(std::to_string(mark.second));
            autoEditorRulerContent_->AppendChild(std::move(label));
        }
    }

    float minv = 0.0f;
    float maxv = 1.0f;
    autoTargetRange(clip, minv, maxv);
    const float span = std::max(1e-6f, maxv - minv);

    auto yFor = [&](float value) {
        const float t = std::clamp((value - minv) / span, 0.0f, 1.0f);
        return static_cast<double>(static_cast<float>(height) * (1.0f - t));
    };

    for (double b = 0.0; b <= clip.lengthBeats + 1e-9; b += grid) {
        Rml::ElementPtr line = document_->CreateElement("div");
        line->SetClass("ae-vline", true);
        line->SetProperty("left", px(b * ppb));
        autoEditorGrid_->AppendChild(std::move(line));
    }
    for (const auto& mark : barMarks) {
        const double local = mark.first - clip.startBeats;
        if (local < -1e-6 || local > clip.lengthBeats + 1e-6) continue;
        Rml::ElementPtr line = document_->CreateElement("div");
        line->SetClass("ae-vline", true);
        line->SetClass("beat", true);
        line->SetProperty("left", px(local * ppb));
        autoEditorGrid_->AppendChild(std::move(line));
    }
    for (int i = 1; i < 4; ++i) {
        Rml::ElementPtr line = document_->CreateElement("div");
        line->SetClass("ae-hline", true);
        line->SetProperty("top", px(height * i / 4.0));
        autoEditorGrid_->AppendChild(std::move(line));
    }

    const auto& pts = clip.points;
    for (std::size_t i = 1; i < pts.size(); ++i) {
        const double x1 = (pts[i - 1].beat - clip.startBeats) * ppb;
        const double y1 = yFor(pts[i - 1].value);
        const double x2 = (pts[i].beat - clip.startBeats) * ppb;
        const double y2 = yFor(pts[i].value);
        const double dx = x2 - x1;
        const double dy = y2 - y1;
        const double len = std::sqrt(dx * dx + dy * dy);
        const double angle = std::atan2(dy, dx) * 180.0 / 3.14159265358979323846;
        Rml::ElementPtr seg = document_->CreateElement("div");
        seg->SetClass("ae-seg", true);
        seg->SetProperty("left", px(x1));
        seg->SetProperty("top", px(y1 - 1.0));
        seg->SetProperty("width", px(len));
        seg->SetProperty("transform", "rotate(" + std::to_string(angle) + "deg)");
        autoEditorGrid_->AppendChild(std::move(seg));
    }
    for (std::size_t i = 0; i < pts.size(); ++i) {
        Rml::ElementPtr dot = document_->CreateElement("div");
        dot->SetClass("ae-point", true);
        dot->SetId("aep:" + std::to_string(i));
        dot->SetProperty("left", px((pts[i].beat - clip.startBeats) * ppb));
        dot->SetProperty("top", px(yFor(pts[i].value)));
        dot->AddEventListener("mousedown", this);
        dot->AddEventListener("dblclick", this);
        autoEditorGrid_->AppendChild(std::move(dot));
    }

    {
        Rml::ElementPtr head = document_->CreateElement("div");
        head->SetClass("ae-playhead", true);
        head->SetId("ae-playhead");
        head->AddEventListener("mousedown", this);
        autoEditorPlayhead_ = head.get();
        autoEditorGrid_->AppendChild(std::move(head));
        lastAePlayheadLeft_ = -1.0f;
        aePlayheadVisible_ = false;
    }

    if (autoEditorScroll_) {
        autoEditorScroll_->SetScrollLeft(prevLeft);
        autoEditorScroll_->SetScrollTop(prevTop);
        if (autoEditorRuler_) autoEditorRuler_->SetScrollLeft(prevLeft);
    }
    updateEditorPlayheads();
}

void App::handleAutomationGridDoubleClick(float mouse_x, float mouse_y) {
    if (autoEditClip_ == 0 || !autoEditorGrid_) return;
    const AutomationClip* clip = project_.findAutomationClip(autoEditTrack_, autoEditClip_);
    if (!clip) return;
    const double left = autoEditorGrid_->GetAbsoluteLeft();
    const double top = autoEditorGrid_->GetAbsoluteTop();
    const double height = autoEditorGrid_->GetClientHeight();
    if (height <= 0.0 || autoEditPxPerBeat_ <= 0.0) return;

    double beat = clip->startBeats + (mouse_x - left) / autoEditPxPerBeat_;
    beat = std::clamp(beat, clip->startBeats, clip->startBeats + clip->lengthBeats);
    beat = clip->startBeats +
           std::round((beat - clip->startBeats) / autoEditGridBeats_) * autoEditGridBeats_;

    float minv = 0.0f;
    float maxv = 1.0f;
    autoTargetRange(*clip, minv, maxv);
    const float t = static_cast<float>(std::clamp((mouse_y - top) / height, 0.0, 1.0));
    const float value = maxv - t * (maxv - minv);

    AutomationClip edited = *clip;
    edited.points.push_back({beat, value});
    undo_.perform(
        std::make_unique<SetAutomationClipCommand>(autoEditTrack_, edited, "Add point"));
    buildAutomationEditor();
}

void App::handleAutomationPointClick(const Rml::String& element_id) {
    if (element_id.rfind("aep:", 0) != 0) return;
    autoPointDragging_ = false;
    autoDragPoint_ = -1;
    const AutomationClip* clip = project_.findAutomationClip(autoEditTrack_, autoEditClip_);
    if (!clip) return;
    int index = -1;
    try {
        index = std::stoi(element_id.substr(4));
    } catch (...) {
        return;
    }
    if (index < 0 || index >= static_cast<int>(clip->points.size())) return;

    AutomationClip edited = *clip;
    edited.points.erase(edited.points.begin() + index);
    undo_.perform(
        std::make_unique<SetAutomationClipCommand>(autoEditTrack_, edited, "Remove point"));
    buildAutomationEditor();
}

void App::beginAutomationPointDrag(const Rml::String& element_id, float, float) {
    if (element_id.rfind("aep:", 0) != 0) return;
    const AutomationClip* clip = project_.findAutomationClip(autoEditTrack_, autoEditClip_);
    if (!clip) return;
    int index = -1;
    try {
        index = std::stoi(element_id.substr(4));
    } catch (...) {
        return;
    }
    if (index < 0 || index >= static_cast<int>(clip->points.size())) return;

    autoEditPreview_ = *clip;
    autoDragPoint_ = index;
    autoDragOriginal_ = clip->points[index];
    autoDragPending_ = autoDragOriginal_;
    autoPointDragging_ = true;
    dragMode_ = DragMode::AutoPoint;
    if (autoEditorValue_) {
        autoEditorValue_->SetInnerRML(
            automationValueText(autoEditTrack_, *clip, autoDragPending_.value));
    }
}

void App::updateAutomationPointDrag(float mouse_x, float mouse_y) {
    if (!autoPointDragging_ || autoDragPoint_ < 0 || !autoEditorGrid_) return;
    if (autoDragPoint_ >= static_cast<int>(autoEditPreview_.points.size())) return;
    const double left = autoEditorGrid_->GetAbsoluteLeft();
    const double top = autoEditorGrid_->GetAbsoluteTop();
    const double height = autoEditorGrid_->GetClientHeight();
    if (height <= 0.0 || autoEditPxPerBeat_ <= 0.0) return;

    double beat = autoEditPreview_.startBeats + (mouse_x - left) / autoEditPxPerBeat_;
    beat = std::clamp(beat, autoEditPreview_.startBeats,
                      autoEditPreview_.startBeats + autoEditPreview_.lengthBeats);

    if (!altHeld()) {
        beat = autoEditPreview_.startBeats +
               std::round((beat - autoEditPreview_.startBeats) / autoEditGridBeats_) *
                   autoEditGridBeats_;
    }

    float minv = 0.0f;
    float maxv = 1.0f;
    autoTargetRange(autoEditPreview_, minv, maxv);
    const float t = static_cast<float>(std::clamp((mouse_y - top) / height, 0.0, 1.0));
    autoDragPending_.beat = beat;
    autoDragPending_.value = maxv - t * (maxv - minv);
    autoEditPreview_.points[autoDragPoint_] = autoDragPending_;
    if (autoEditorValue_) {
        autoEditorValue_->SetInnerRML(
            automationValueText(autoEditTrack_, autoEditPreview_, autoDragPending_.value));
    }
    buildAutomationEditor();
}

void App::endAutomationPointDrag() {
    if (!autoPointDragging_ || autoDragPoint_ < 0) return;
    autoPointDragging_ = false;
    if (autoDragPoint_ < static_cast<int>(autoEditPreview_.points.size())) {
        autoEditPreview_.points[autoDragPoint_] = autoDragPending_;
    }
    const bool moved = autoDragPending_.beat != autoDragOriginal_.beat ||
                       autoDragPending_.value != autoDragOriginal_.value;
    if (moved) {
        undo_.perform(std::make_unique<SetAutomationClipCommand>(autoEditTrack_, autoEditPreview_,
                                                                 "Move point"));
    }
    autoDragPoint_ = -1;
    dragMode_ = DragMode::None;
    buildAutomationEditor();
}

void App::beginAutomationResize(Rml::Element* element, float mouse_x, int edge) {
    TrackId track_id = 0;
    AutomationClipId clip_id = 0;
    if (!parseAutomationId(element->GetId(), track_id, clip_id)) return;
    const AutomationClip* clip = project_.findAutomationClip(track_id, clip_id);
    if (!clip) return;

    autoResizeTrack_ = track_id;
    autoResizeClip_ = clip_id;
    autoResizeElement_ = element->GetParentNode();  // the .auto-clip
    autoResizeOriginal_ = *clip;
    autoResizePending_ = *clip;
    dragMode_ = edge == 1 ? DragMode::AutoResizeLeft : DragMode::AutoResizeRight;
    updateAutomationResize(mouse_x, true);
}

void App::updateAutomationResize(float mouse_x, bool snapToGrid) {
    if (!autoResizeElement_) return;
    Rml::Element* row = autoResizeElement_->GetParentNode();
    if (!row) return;
    const double origin = row->GetAbsoluteLeft();
    const double raw_beat = xToBeat(mouse_x - origin);
    const double mouse_beat = snapToGrid ? snap(raw_beat) : raw_beat;
    const double minLength = snapToGrid ? gridBeatsAt(raw_beat) : kMinFreeBeats;
    const double originalEnd = autoResizeOriginal_.startBeats + autoResizeOriginal_.lengthBeats;

    autoResizePending_ = autoResizeOriginal_;
    if (dragMode_ == DragMode::AutoResizeRight) {
        const double newEnd = std::max(
            mouse_beat, autoResizeOriginal_.startBeats + minLength);
        autoResizePending_.lengthBeats = newEnd - autoResizeOriginal_.startBeats;
    } else {
        const double newStart =
            std::clamp(mouse_beat, 0.0, std::max(0.0, originalEnd - minLength));
        autoResizePending_.startBeats = newStart;
        autoResizePending_.lengthBeats = originalEnd - newStart;
    }
    autoResizeElement_->SetProperty("left", px(beatToX(autoResizePending_.startBeats)));
    autoResizeElement_->SetProperty(
        "width", px(beatToX(autoResizePending_.startBeats + autoResizePending_.lengthBeats) -
                    beatToX(autoResizePending_.startBeats)));

    // Points are absolute, so the curve is redrawn against the new left edge
    // (first child, see appendAutomationStrip).
    if (Rml::Element* curve = autoResizeElement_->GetFirstChild()) {
        float minv = 0.0f;
        float maxv = 1.0f;
        autoTargetRange(autoResizePending_, minv, maxv);
        curve->SetInnerRML("");
        renderAutomationCurve(curve, autoResizePending_, 40.0, minv, maxv);
    }
}

void App::endAutomationResize() {
    if (autoResizeTrack_ == 0 || autoResizeElement_ == nullptr) return;
    if (autoResizePending_.startBeats != autoResizeOriginal_.startBeats ||
        autoResizePending_.lengthBeats != autoResizeOriginal_.lengthBeats) {
        undo_.perform(std::make_unique<SetAutomationClipCommand>(
            autoResizeTrack_, autoResizePending_, "Resize automation"));
    }
    autoResizeTrack_ = 0;
    autoResizeClip_ = 0;
    autoResizeElement_ = nullptr;
    dragMode_ = DragMode::None;
}

void App::beginAutomationMove(Rml::Element* element, float mouse_x) {
    TrackId track_id = 0;
    AutomationClipId clip_id = 0;
    if (!parseAutomationId(element->GetId(), track_id, clip_id)) return;
    const AutomationClip* clip = project_.findAutomationClip(track_id, clip_id);
    if (!clip) return;

    autoMoveTrack_ = track_id;
    autoMoveClip_ = clip_id;
    autoMoveElement_ = element;
    autoMoveOriginal_ = *clip;
    autoMovePending_ = *clip;
    autoMoveGrabBeats_ = xToBeat(mouse_x - element->GetAbsoluteLeft());
    dragMode_ = DragMode::AutoMove;
    dragCollapseOnClick_ = false;
    dragMoved_ = false;
    buildDragGroup(clip->startBeats);
}

void App::updateAutomationMove(float mouse_x, bool snapToGrid) {
    if (!autoMoveElement_) return;
    dragMoved_ = true;
    Rml::Element* row = autoMoveElement_->GetParentNode();
    if (!row) return;
    const double origin = row->GetAbsoluteLeft();
    double start = xToBeat(mouse_x - origin) - autoMoveGrabBeats_;
    start = std::max(snapToGrid ? snap(start) : start, 0.0);
    double delta = start - autoMoveOriginal_.startBeats;

    if (dragGroup_) {
        if (dragGroupMinStart_ + delta < 0.0) delta = -dragGroupMinStart_;
        start = autoMoveOriginal_.startBeats + delta;
        for (const DragClipRef& ref : dragGroupClips_) {
            if (ref.element)
                ref.element->SetProperty("left", px(beatToX(ref.originalStart + delta)));
        }
        for (const DragAutoRef& ref : dragGroupAutos_) {
            if (ref.element)
                ref.element->SetProperty("left", px(beatToX(ref.originalStart + delta)));
        }
    }

    autoMovePending_ = autoMoveOriginal_;
    autoMovePending_.startBeats = start;
    for (AutomationPoint& point : autoMovePending_.points) point.beat += delta;

    autoMoveElement_->SetProperty("left", px(beatToX(start)));
}

void App::endAutomationMove() {
    if (autoMoveTrack_ == 0 || autoMoveElement_ == nullptr) return;
    const double delta = autoMovePending_.startBeats - autoMoveOriginal_.startBeats;
    if (dragGroup_) {
        commitDragGroup(delta);
    } else if (delta != 0.0) {
        undo_.perform(std::make_unique<SetAutomationClipCommand>(
            autoMoveTrack_, autoMovePending_, "Move automation"));
    }
    if (dragCollapseOnClick_ && !dragMoved_) {
        selectedClips_.clear();
        selectedAutoClips_.clear();
        selectedClip_ = 0;
        selectedAutoClips_.insert(autoMoveClip_);
        refreshClipSelection();
    }
    autoMoveTrack_ = 0;
    autoMoveClip_ = 0;
    autoMoveElement_ = nullptr;
    dragGroup_ = false;
    dragCollapseOnClick_ = false;
    dragMoved_ = false;
    dragGroupClips_.clear();
    dragGroupAutos_.clear();
    dragMode_ = DragMode::None;
}

void App::selectAutomation(TrackId track_id, AutomationClipId clip_id, bool additive) {
    (void)track_id;
    if (!additive) {
        selectedAutoClips_.clear();
        selectedClips_.clear();
        selectedClip_ = 0;
    }
    selectedAutoClips_.insert(clip_id);
    refreshClipSelection();
}

void App::buildClipContent(Rml::Element* content, const Clip& clip) {
    if (clip.type == ClipType::Midi) {
        const double clipLen = std::max(clip.lengthBeats, 0.001);
        // Each note becomes a DOM element; a dense clip would otherwise flood
        // the timeline (and every relayout/hit test). Sample down to a bound.
        constexpr std::size_t kMaxPreviewNotes = 256;
        const std::size_t count = clip.notes.size();
        const std::size_t stride =
            count > kMaxPreviewNotes ? (count + kMaxPreviewNotes - 1) / kMaxPreviewNotes : 1;
        std::size_t index = 0;
        for (const MidiNote& note : clip.notes) {
            if (stride > 1 && (index++ % stride) != 0) continue;
            const double noteStart = std::clamp(note.startBeats, 0.0, clipLen);
            const double noteEnd = std::clamp(note.startBeats + note.lengthBeats, 0.0, clipLen);
            if (noteEnd - noteStart <= 1e-6) continue;

            Rml::ElementPtr noteEl = document_->CreateElement("div");
            noteEl->SetClass("clip-note", true);
            const double pitchT = std::clamp((note.pitch - 36.0) / (84.0 - 36.0), 0.0, 1.0);
            noteEl->SetProperty("left", pct(noteStart / clipLen * 100.0));
            noteEl->SetProperty("width", pct(std::max(0.4, (noteEnd - noteStart) / clipLen * 100.0)));
            noteEl->SetProperty("top", pct((1.0 - pitchT) * 78.0 + 6.0));
            content->AppendChild(std::move(noteEl));
        }
        return;
    }

    appendWaveform(content, clip);
}

void App::appendWaveform(Rml::Element* clip_element, const Clip& clip) {
    const std::vector<float>& peaks = peaksForSource(clip.source);
    if (peaks.empty()) return;
    const double assetSeconds = engine_.assetDurationSeconds(clip.source);
    if (assetSeconds <= 0.0) return;

    const double windowLen =
        clip.lengthBeats > 0.0
            ? (beatToX(clip.startBeats + clip.lengthBeats) - beatToX(clip.startBeats)) /
                  pixelsPerSecond_
            : 0.0;
    if (windowLen <= 0.0) return;

    const double windowStart = clip.offsetSeconds;
    const double windowEnd = windowStart + windowLen;
    const int bars = static_cast<int>(peaks.size());
    const double barSeconds = assetSeconds / bars;

    for (int i = 0; i < bars; ++i) {
        const double barStart = i * barSeconds;
        const double barEnd = barStart + barSeconds;
        if (barEnd <= windowStart || barStart >= windowEnd) continue;

        const double f0 = (std::max(barStart, windowStart) - windowStart) / windowLen;
        const double f1 = (std::min(barEnd, windowEnd) - windowStart) / windowLen;

        Rml::ElementPtr bar = document_->CreateElement("div");
        bar->SetClass("clip-wave", true);
        const double amplitude = std::clamp(static_cast<double>(peaks[i]), 0.0, 1.0);
        bar->SetProperty("left", pct(f0 * 100.0));
        bar->SetProperty("width", pct(std::max(0.1, (f1 - f0) * 100.0)));
        bar->SetProperty("top", pct((1.0 - amplitude) * 50.0));
        bar->SetProperty("height", pct(amplitude * 100.0));
        clip_element->AppendChild(std::move(bar));
    }
}

std::vector<float> App::computeWaveformPeaks(const AudioClipData& data, std::size_t max_bars) {
    const std::size_t frames = data.frameCount();
    const int channels = std::max(1, data.channels);
    const std::size_t window = Engine::kWaveformWindow;

    // Same fixed-window envelope the live recording preview uses.
    std::vector<float> base;
    for (std::size_t start = 0; start < frames; start += window) {
        const std::size_t end = std::min(frames, start + window);
        float peak = 0.0f;
        for (std::size_t frame = start; frame < end; ++frame) {
            peak = std::max(peak, std::fabs(data.samples[frame * channels]));
        }
        base.push_back(peak);
    }
    if (base.empty()) return {};

    const std::size_t group = std::max<std::size_t>(1, (base.size() + max_bars - 1) / max_bars);
    std::vector<float> peaks((base.size() + group - 1) / group, 0.0f);
    for (std::size_t i = 0; i < base.size(); ++i) {
        peaks[i / group] = std::max(peaks[i / group], base[i]);
    }

    float globalMax = 0.0f;
    for (float value : peaks) globalMax = std::max(globalMax, value);
    if (globalMax > 1e-6f) {
        for (float& value : peaks) value /= globalMax;
    }
    return peaks;
}

const std::vector<float>& App::peaksForSource(const std::string& source) {
    const auto existing = peakCache_.find(source);
    if (existing != peakCache_.end()) return existing->second;

    std::vector<float> peaks;
    const std::shared_ptr<const AudioClipData> data = engine_.asset(source);
    if (data && data->frameCount() > 0) {
        peaks = computeWaveformPeaks(*data, 800);
    }

    return peakCache_.emplace(source, std::move(peaks)).first->second;
}

void App::updateRecordingPreview() {
    if (!recording_) return;
    const double position =
        std::clamp(project_.transport().positionBeats.load(), 0.0, timelineBeats_);
    const double length = std::max(0.1, position - recordingStartBeat_);

    if (recordingAudio_) {
        const double stepBase =
            beatToX(recordingStartBeat_ + length) - beatToX(recordingStartBeat_);
        const double sampleRate = engine_.recordingSampleRate();
        for (AudioRecordPreview& preview : audioRecordPreviews_) {
            if (!preview.element) continue;
            preview.element->SetProperty("left", px(beatToX(recordingStartBeat_)));
            preview.element->SetProperty("width", px(stepBase));

            const std::vector<float>& peaks = engine_.recordingPeaks(preview.channel);
            if (peaks.empty()) continue;

            // Group (max-pool) buckets only to bound the element count; bar
            // positions otherwise stay fixed in time as the take grows.
            constexpr std::size_t kMaxBars = 800;
            const std::size_t group =
                std::max<std::size_t>(1, (peaks.size() + kMaxBars - 1) / kMaxBars);
            const std::size_t bars = (peaks.size() + group - 1) / group;
            preview.display.assign(bars, 0.0f);
            for (std::size_t i = 0; i < peaks.size(); ++i) {
                float& bucket = preview.display[i / group];
                bucket = std::max(bucket, peaks[i]);
            }

            for (float peak : preview.display) preview.scale = std::max(preview.scale, peak);
            const double scale = preview.scale > 1e-4f ? preview.scale : 1.0f;

            while (preview.bars.size() < preview.display.size()) {
                Rml::ElementPtr bar = document_->CreateElement("div");
                bar->SetClass("clip-wave", true);
                Rml::Element* raw = bar.get();
                preview.element->AppendChild(std::move(bar));
                preview.bars.push_back(raw);
            }

            for (std::size_t i = preview.display.size(); i < preview.bars.size(); ++i) {
                if (preview.bars[i]) preview.bars[i]->SetProperty("display", "none");
            }

            const double stepPx =
                sampleRate > 0.0
                    ? static_cast<double>(engine_.recordingPeakWindow()) / sampleRate *
                          pixelsPerSecond_ * static_cast<double>(group)
                    : 0.0;
            for (std::size_t i = 0; i < preview.display.size(); ++i) {
                Rml::Element* bar = preview.bars[i];
                if (!bar) continue;
                const double amplitude =
                    std::clamp(static_cast<double>(preview.display[i]) / scale, 0.0, 1.0);
                bar->SetProperty("display", "block");
                bar->SetProperty("left", px(static_cast<double>(i) * stepPx));
                bar->SetProperty("width", px(std::max(1.0, stepPx)));
                bar->SetProperty("top", pct((1.0 - amplitude) * 50.0));
                bar->SetProperty("height", pct(amplitude * 100.0));
            }
        }
        return;
    }

    if (!recordingClipElement_) return;
    recordingClipElement_->SetProperty("left", px(beatToX(recordingStartBeat_)));
    recordingClipElement_->SetProperty(
        "width", px(beatToX(recordingStartBeat_ + length) - beatToX(recordingStartBeat_)));

    if (!recordingPitch_.empty()) {
        ensureRecordingAutomationRow();
        if (recordingAutoStrip_) {
            const double baseX = beatToX(recordingStartBeat_);
            const double endBeat = std::max(position, recordingPitch_.back().beat);
            recordingAutoStrip_->SetProperty("left", px(baseX));
            recordingAutoStrip_->SetProperty(
                "width", px(std::max(2.0, beatToX(endBeat) - baseX)));

            const double heightPx = 40.0;
            auto yFor = [&](float value) {
                const float t = std::clamp((value + 1.0f) * 0.5f, 0.0f, 1.0f);
                return heightPx * (1.0 - static_cast<double>(t));
            };
            // Append only the new segments each frame; positions are absolute so
            // the existing line stays put as the take grows.
            while (recordingPitchDrawn_ + 1 < recordingPitch_.size()) {
                const AutomationPoint& a = recordingPitch_[recordingPitchDrawn_];
                const AutomationPoint& b = recordingPitch_[recordingPitchDrawn_ + 1];
                const double x0 = beatToX(a.beat) - baseX;
                const double x1 = beatToX(b.beat) - baseX;
                const double y0 = yFor(a.value);
                const double y1 = yFor(b.value);
                const double dx = x1 - x0;
                const double dy = y1 - y0;
                const double len = std::sqrt(dx * dx + dy * dy);
                if (len >= 0.5) {
                    const double angle = std::atan2(dy, dx) * 180.0 / 3.14159265358979323846;
                    Rml::ElementPtr seg = document_->CreateElement("div");
                    seg->SetClass("auto-seg", true);
                    seg->SetProperty("left", px(x0));
                    seg->SetProperty("top", px(y0 - 1.0));
                    seg->SetProperty("width", px(len));
                    seg->SetProperty("transform", "rotate(" + std::to_string(angle) + "deg)");
                    recordingAutoStrip_->AppendChild(std::move(seg));
                }
                ++recordingPitchDrawn_;
            }
        }
    }

    for (const auto& entry : activeNotes_) {
        const auto element = recordingActiveElements_.find(entry.first);
        if (element == recordingActiveElements_.end() || !element->second) continue;
        const double noteLength = std::max(0.02, position - entry.second.first);
        element->second->SetProperty(
            "width", px(beatToX(entry.second.first + noteLength) - beatToX(entry.second.first)));
    }
}

Rml::Element* App::laneForTrack(TrackId track_id) {
    const std::vector<Track>& tracks = project_.tracks();
    for (std::size_t i = 0; i < tracks.size() && i < laneElements_.size(); ++i) {
        if (tracks[i].id == track_id) return laneElements_[i];
    }
    return nullptr;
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

bool App::parseFaderId(const Rml::String& element_id, TrackId& track_id) {
    if (element_id.rfind("fader:", 0) != 0) return false;
    try {
        track_id = std::stoull(element_id.substr(6));
    } catch (...) {
        return false;
    }
    return true;
}

bool App::parseInsertId(const Rml::String& element_id, TrackId& track_id, std::uint64_t& slot_id) {
    if (element_id.rfind("insert:", 0) != 0) return false;
    const size_t separator = element_id.find(':', 7);
    if (separator == Rml::String::npos) return false;
    try {
        track_id = std::stoull(element_id.substr(7, separator - 7));
        slot_id = std::stoull(element_id.substr(separator + 1));
    } catch (...) {
        return false;
    }
    return true;
}

bool App::parseChainId(const Rml::String& element_id, TrackId& track_id, std::uint64_t& slot_id) {
    const size_t prefix = element_id.find(':');
    if (prefix == Rml::String::npos) return false;
    const size_t separator = element_id.find(':', prefix + 1);
    if (separator == Rml::String::npos) return false;
    try {
        track_id = std::stoull(element_id.substr(prefix + 1, separator - prefix - 1));
        slot_id = std::stoull(element_id.substr(separator + 1));
    } catch (...) {
        return false;
    }
    return true;
}

Rml::String App::makeClipId(TrackId track_id, ClipId clip_id) {
    return "clip:" + std::to_string(track_id) + ":" + std::to_string(clip_id);
}

Rml::String App::makeFaderId(TrackId track_id) {
    return "fader:" + std::to_string(track_id);
}

Rml::String App::makeTrackId(TrackId track_id) {
    return "track:" + std::to_string(track_id);
}

const PluginSlot* App::findTrackPlugin(TrackId track_id, std::uint64_t slot_id) const {
    const Track* track = project_.findTrack(track_id);
    if (!track) return nullptr;
    if (track->instrument && track->instrument->id == slot_id) return &*track->instrument;
    for (const PluginSlot& slot : track->inserts) {
        if (slot.id == slot_id) return &slot;
    }
    return nullptr;
}

Rml::String App::makeInsertId(TrackId track_id, std::uint64_t slot_id) {
    return "insert:" + std::to_string(track_id) + ":" + std::to_string(slot_id);
}

Rml::String App::makeAutomationId(TrackId track_id, AutomationClipId clip_id) {
    return "auto:" + std::to_string(track_id) + ":" + std::to_string(clip_id);
}

bool App::parseAutomationId(const Rml::String& element_id, TrackId& track_id,
                            AutomationClipId& clip_id) {
    const std::size_t first = element_id.find(':');
    if (first == Rml::String::npos) return false;
    const std::size_t second = element_id.find(':', first + 1);
    if (second == Rml::String::npos) return false;
    try {
        track_id = std::stoull(element_id.substr(first + 1, second - first - 1));
        clip_id = std::stoull(element_id.substr(second + 1));
    } catch (...) {
        return false;
    }
    return true;
}

void App::ProcessEvent(Rml::Event& event) {
    const Rml::String& type = event.GetType();

    if (type == "mousedown" && context_ && event.GetCurrentElement() == context_->GetRootElement()) {
        bool onKeyboard = false;
        for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode()) {
            if (e == keyboardWindow_) {
                onKeyboard = true;
                break;
            }
        }
        setQwertyCapture(onKeyboard);
        return;
    }

    // The whole UI is frozen while a render is in flight: the audio device is
    // stopped and the engine is being driven by the export loop. The dialog's
    // own buttons are data-bound and guard themselves.
    if (exporting_) return;

    if (type == "mousescroll") {
        Rml::Element* current = event.GetCurrentElement();
        const float dx = event.GetParameter<float>("wheel_delta_x", 0.0f);
        const float dy = event.GetParameter<float>("wheel_delta_y", 0.0f);
        const float delta = dx != 0.0f ? dx : dy;
        // The backend's cached modifier state goes stale after a key release,
        // so query the live key state instead.
        bool shift = false;
        const bool ctrl = ctrlOrCmdHeld();
        if (GLFWwindow* window = glfwGetCurrentContext()) {
            shift = glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                    glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;
        }
        const double zoomFactor = std::pow(1.15, static_cast<double>(delta));
        const double mouse_x = event.GetParameter<float>("mouse_x", 0.0f);

        if (current == timeline_) {
            if (ctrl && delta != 0.0f) {
                // Ctrl+wheel zooms the timeline, anchored at the cursor.
                zoomTimeline(zoomFactor, mouse_x);
            } else if (shift && rows_) {
                // Shift+wheel scrolls the track list vertically.
                const float step = delta * 64.0f * static_cast<float>(uiScale_);
                const float maxTop =
                    std::max(0.0f, rows_->GetScrollHeight() - rows_->GetClientHeight());
                rows_->SetScrollTop(
                    std::clamp(rows_->GetScrollTop() + step, 0.0f, maxTop));
            } else {
                scrollTimelineBy(static_cast<double>(delta) * 64.0 * uiScale_);
            }
            event.StopPropagation();
        } else if (autoEditorScroll_ &&
                   (current == autoEditorScroll_ || current == autoEditorRuler_)) {
            if (ctrl && delta != 0.0f) {
                zoomAutomationEditor(zoomFactor, mouse_x);
            } else {
                const float maxLeft = std::max(0.0f, autoEditorGrid_->GetClientWidth() -
                                                        autoEditorScroll_->GetClientWidth());
                const float left = std::clamp(
                    autoEditorScroll_->GetScrollLeft() - delta * 64.0f, 0.0f, maxLeft);
                autoEditorScroll_->SetScrollLeft(left);
                if (autoEditorRuler_) autoEditorRuler_->SetScrollLeft(left);
            }
            event.StopPropagation();
        } else if (prScroll_) {
            if (ctrl && delta != 0.0f) {
                zoomPianoRoll(zoomFactor, mouse_x);
            } else if (shift) {
                const float maxTop = std::max(
                    0.0f, prGrid_->GetClientHeight() - prScroll_->GetClientHeight());
                const float top = std::clamp(
                    prScroll_->GetScrollTop() + delta * 64.0f, 0.0f, maxTop);
                prScroll_->SetScrollTop(top);
                if (prKeys_) prKeys_->SetScrollTop(top);
            } else {
                const float maxLeft = std::max(
                    0.0f, prGrid_->GetClientWidth() - prScroll_->GetClientWidth());
                const float left = std::clamp(
                    prScroll_->GetScrollLeft() - delta * 64.0f, 0.0f, maxLeft);
                prScroll_->SetScrollLeft(left);
                if (prRuler_) prRuler_->SetScrollLeft(left);
            }
            event.StopPropagation();
        }
        return;
    }

    if (type == "keyup") {
        keysDown_.erase(event.GetParameter<int>("key_identifier", 0));
        return;
    }

    if (type == "keydown") {
        Rml::Element* focused = context_ ? context_->GetFocusElement() : nullptr;
        if (focused && focused->GetTagName() == "input") return;
        const int key = event.GetParameter<int>("key_identifier", 0);
        const bool ctrl = event.GetParameter<int>("ctrl_key", 0) != 0 ||
                          event.GetParameter<int>("meta_key", 0) != 0;
        const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
        if (ctrl && key == Rml::Input::KI_Z) {
            if (shift) {
                undo_.redo();
            } else {
                undo_.undo();
            }
            event.StopPropagation();
            return;
        }
        if ((key == Rml::Input::KI_DELETE || key == Rml::Input::KI_BACK) && !selectedNotes_.empty()) {
            deleteSelectedNotes();
            event.StopPropagation();
            return;
        }
        if (key == Rml::Input::KI_R && selectedTrack_ != 0) {
            toggleRecord(selectedTrack_);
            event.StopPropagation();
        }
        return;
    }

    if (type == "change") {
        Rml::Element* element = event.GetCurrentElement();
        if (!element) return;
        const Rml::String& id = element->GetId();
        if (id.rfind("trackname:", 0) == 0) {
            try {
                const TrackId trackId = std::stoull(id.substr(10));
                Rml::ElementFormControl* control =
                    rmlui_dynamic_cast<Rml::ElementFormControl*>(element);
                std::string name = control ? control->GetValue() : std::string();
                if (name.empty()) name = "Track";
                const Track* track = project_.findTrack(trackId);
                if (track && track->name != name) {
                    undo_.perform(std::make_unique<SetTrackNameCommand>(trackId, std::move(name)));
                }
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("mixout:", 0) == 0) {
            try {
                const TrackId trackId = std::stoull(id.substr(7));
                Rml::ElementFormControl* control =
                    rmlui_dynamic_cast<Rml::ElementFormControl*>(element);
                const std::string value = control ? control->GetValue() : std::string();
                const TrackId dest = value.empty() ? kMasterTrackId : std::stoull(value);
                const Track* track = project_.findTrack(trackId);
                if (track && track->output != dest && project_.canRoute(trackId, dest)) {
                    undo_.perform(std::make_unique<SetTrackOutputCommand>(trackId, dest));
                }
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("route:", 0) == 0) {
            try {
                const int channel = std::stoi(id.substr(6));
                Rml::ElementFormControl* control =
                    rmlui_dynamic_cast<Rml::ElementFormControl*>(element);
                const std::string value = control ? control->GetValue() : std::string("0");
                const TrackId track = value.empty() ? 0 : std::stoull(value);
                if (project_.audioInputRoute(channel) != track) {
                    undo_.perform(
                        std::make_unique<SetAudioInputRouteCommand>(channel, track));
                }
            } catch (...) {
            }
            event.StopPropagation();
        }
        return;
    }

    if (type == "mousedown") {
        Rml::Element* element = event.GetCurrentElement();
        if (!element) return;
        const Rml::String& id = element->GetId();
        const float mouse_x = event.GetParameter<float>("mouse_x", 0.0f);
        const float mouse_y = event.GetParameter<float>("mouse_y", 0.0f);
        const int button = event.GetParameter<int>("button", 0);
        if (button == 1) {
            hideContextMenu();

            Rml::Element* target = event.GetTargetElement();

            // A plugin row in a track header (instrument or insert, master too).
            for (Rml::Element* e = target; e; e = e->GetParentNode()) {
                const Rml::String& eid = e->GetId();
                TrackId pluginTrack = 0;
                std::uint64_t slotId = 0;
                if (eid.rfind("source:", 0) == 0) {
                    try {
                        pluginTrack = std::stoull(eid.substr(7));
                    } catch (...) {
                    }
                    if (const PluginSlot* inst = project_.findInstrument(pluginTrack)) {
                        slotId = inst->id;
                    }
                } else if (eid.rfind("track:", 0) == 0) {
                    break;
                } else if (!parseInsertId(eid, pluginTrack, slotId)) {
                    continue;
                }
                const PluginSlot* slot = slotId != 0 ? findTrackPlugin(pluginTrack, slotId) : nullptr;
                if (!slot) break;
                contextPluginTrack_ = pluginTrack;
                contextPluginSlot_ = slotId;
                showContextMenu(mouse_x, mouse_y,
                                {{"ctx:toggleplugin", project_.pluginEnabled(*slot)
                                                          ? "Disable plugin"
                                                          : "Enable plugin"}});
                event.StopPropagation();
                return;
            }

            TrackId headerTrack = 0;
            for (Rml::Element* e = target; e; e = e->GetParentNode()) {
                const Rml::String& eid = e->GetId();
                if (eid.rfind("track:", 0) == 0) {
                    try {
                        headerTrack = std::stoull(eid.substr(6));
                    } catch (...) {
                    }
                    break;
                }
            }
            if (headerTrack != 0 && headerTrack != kMasterTrackId) {
                contextTrack_ = headerTrack;
                selectTrack(headerTrack);
                showContextMenu(mouse_x, mouse_y, {{"ctx:duplicatetrack", "Duplicate track"},
                                                   {"ctx:removetrack", "Delete track"}});
                event.StopPropagation();
                return;
            }

            if (id.rfind("auto:", 0) == 0) {
                TrackId trackId = 0;
                AutomationClipId clipId = 0;
                if (parseAutomationId(id, trackId, clipId)) {
                    if (!isAutomationSelected(clipId)) {
                        selectTrack(trackId);
                        selectAutomation(trackId, clipId);
                    }
                    const bool multi =
                        currentClipSelection().size() + selectedAutoClips_.size() > 1;
                    showContextMenu(
                        mouse_x, mouse_y,
                        {{"ctx:duplicateauto", multi ? "Duplicate selected" : "Duplicate automation"},
                         {"ctx:removeauto", multi ? "Delete selected" : "Delete automation"}});
                }
                event.StopPropagation();
                return;
            }

            if (id.rfind("clip:", 0) == 0) {
                TrackId trackId = 0;
                ClipId clipId = 0;
                if (parseClipId(id, trackId, clipId)) {
                    if (selectedClips_.count(clipId) == 0) {
                        selectTrack(trackId);
                        selectedAutoClips_.clear();
                        selectedClip_ = clipId;
                        refreshClipSelection();
                    }
                    const bool multi =
                        currentClipSelection().size() + selectedAutoClips_.size() > 1;
                    showContextMenu(
                        mouse_x, mouse_y,
                        {{"ctx:duplicateclip", multi ? "Duplicate selected" : "Duplicate clip"},
                         {"ctx:removeclip", multi ? "Remove selected" : "Remove clip"}});
                }
            } else {
                const std::size_t colon = id.find(':');
                if (colon != Rml::String::npos && id.compare(0, 4, "note") == 0) {
                    try {
                        const std::uint64_t noteId = std::stoull(id.substr(colon + 1));
                        contextNotes_ = selectedNotes_.count(noteId)
                                            ? selectedNotes_
                                            : std::set<std::uint64_t>{noteId};
                        showNoteContextMenu(mouse_x, mouse_y);
                    } catch (...) {
                    }
                }
            }
            event.StopPropagation();
            return;
        }
        if (id.rfind("ctx:", 0) != 0) hideContextMenu();
        if (id == "ctx:velocity") {
            beginNoteVelocityDrag(mouse_x);
            event.StopPropagation();
            return;
        }
        if (id == "timeline-thumb") {
            beginTimelineScrollDrag(mouse_x);
            event.StopPropagation();
            return;
        }
        if (id == "timeline-hscroll") {
            if (timelineHScroll_) {
                const float left = timelineHScroll_->GetAbsoluteLeft();
                const float width = timelineHScroll_->GetClientWidth();
                if (width > 0.0f) {
                    const double ratio =
                        std::clamp(static_cast<double>((mouse_x - left) / width), 0.0, 1.0);
                    timelineScrollX_ = ratio * maxTimelineScroll();
                    applyTimelineScroll();
                }
            }
            beginTimelineScrollDrag(mouse_x);
            event.StopPropagation();
            return;
        }
        if (id.rfind("note:", 0) == 0) {
            // The note is a single element (no per-edge handle children, which
            // would triple the piano roll's DOM). beginNoteDrag decides move
            // vs. resize from the cursor position.
            beginNoteDrag(id, mouse_x, mouse_y, -1);
            event.StopPropagation();
            return;
        }
        if (id == "pr-header" || id == "ae-header") {
            bool on_control = false;
            for (Rml::Element* e = event.GetTargetElement(); e && e != element;
                 e = e->GetParentNode()) {
                const Rml::String tag = e->GetTagName();
                if (tag == "button" || tag == "select" || tag == "input") {
                    on_control = true;
                    break;
                }
            }
            if (!on_control) {
                beginWindowDrag(element, mouse_x, mouse_y);
                event.StopPropagation();
            }
            return;
        }
        if (id == "pr-grid") {
            // Don't stop propagation here: RmlUi only emits a following
            // dblclick event if the mousedown was not consumed.
            beginBoxSelect(mouse_x, mouse_y);
            return;
        }
        if (id == "pr-ruler" || id == "pr-playhead") {
            beginEditorSeek(mouse_x, false);
            event.StopPropagation();
            return;
        }
        if (id == "ae-ruler" || id == "ae-playhead") {
            beginEditorSeek(mouse_x, true);
            event.StopPropagation();
            return;
        }
        if (id == "ruler") {
            // Don't stop propagation: RmlUi only emits a following dblclick if
            // the mousedown was not consumed (needed to clear the loop).
            const bool alt = altHeld();
            if (ctrlOrCmdHeld()) {
                beginLoopDrag(mouse_x, !alt);
            } else {
                beginSeek(mouse_x, !alt);
            }
        } else if (id == "newtrack") {
            addTrack();
            event.StopPropagation();
        } else if (id.rfind("record:", 0) == 0) {
            try {
                const TrackId trackId = std::stoull(id.substr(7));
                selectTrack(trackId);
                toggleRecord(trackId);
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("mute:", 0) == 0 || id.rfind("solo:", 0) == 0 ||
                   id.rfind("mixmute:", 0) == 0 || id.rfind("mixsolo:", 0) == 0) {
            const bool isSolo = id.rfind("solo:", 0) == 0 || id.rfind("mixsolo:", 0) == 0;
            const std::size_t prefixLen = id.rfind("mix", 0) == 0 ? 8 : 5;
            try {
                const TrackId trackId = std::stoull(id.substr(prefixLen));
                selectTrack(trackId);
                toggleTrackFlag(trackId, isSolo);
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("trackcolor:", 0) == 0) {
            try {
                const TrackId trackId = std::stoull(id.substr(11));
                selectTrack(trackId);
                showColorMenu(mouse_x, mouse_y, trackId);
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("key:", 0) == 0) {
            keyboardDragging_ = true;
            dragKeyboardTo(element);
            event.StopPropagation();
        } else if (id.rfind("clipl:", 0) == 0) {
            beginClipResize(element, mouse_x, 1);
            event.StopPropagation();
        } else if (id.rfind("clipr:", 0) == 0) {
            beginClipResize(element, mouse_x, 2);
            event.StopPropagation();
        } else if (id.rfind("clip:", 0) == 0) {
            beginClipDrag(element, mouse_x, event.GetParameter<int>("shift_key", 0) != 0);
        } else if (id.rfind("fader:", 0) == 0 || id.rfind("pan:", 0) == 0) {
            beginFaderDrag(element, mouse_x);
            event.StopPropagation();
        } else if (id.rfind("source:", 0) == 0) {
            try {
                openSlotWindow(std::stoull(id.substr(7)), SlotMode::Source);
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("addplugin:", 0) == 0) {
            try {
                openSlotWindow(std::stoull(id.substr(10)), SlotMode::Plugins);
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("addauto:", 0) == 0) {
            try {
                openAutomationPicker(std::stoull(id.substr(8)));
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("autoparam:", 0) == 0) {
            const Track* track = project_.findTrack(autoPickerTrack_);
            ParamId param = kInvalidParamId;
            try {
                param = std::stoull(id.substr(10));
            } catch (...) {
            }
            if (track && (param == track->volumeParam || param == track->panParam)) {
                addAutomationForTarget(autoPickerTrack_, AutomationTarget::Param, param);
            }
            event.StopPropagation();
        } else if (id.rfind("autopitch:", 0) == 0) {
            addAutomationForTarget(autoPickerTrack_, AutomationTarget::PitchBend);
            event.StopPropagation();
        } else if (id.rfind("autoplug:", 0) == 0) {
            const std::size_t colon = id.find(':', 9);
            if (colon != Rml::String::npos) {
                try {
                    addPluginAutomation(
                        autoPickerTrack_, std::stoull(id.substr(9, colon - 9)),
                        static_cast<std::uint32_t>(std::stoul(id.substr(colon + 1))));
                } catch (...) {
                }
            }
            event.StopPropagation();
        } else if (id.rfind("autol:", 0) == 0) {
            beginAutomationResize(element, mouse_x, 1);
            event.StopPropagation();
        } else if (id.rfind("autor:", 0) == 0) {
            beginAutomationResize(element, mouse_x, 2);
            event.StopPropagation();
        } else if (id.rfind("auto:", 0) == 0) {
            TrackId trackId = 0;
            AutomationClipId clipId = 0;
            // Don't stop propagation: RmlUi only emits a following dblclick
            // event if the mousedown was not consumed.
            if (parseAutomationId(id, trackId, clipId)) {
                const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
                const bool clickedSelected = isAutomationSelected(clipId);
                if (shift) {
                    selectAutomation(trackId, clipId, true);
                } else if (clickedSelected) {
                    dragCollapseOnClick_ = true;
                } else {
                    selectTrack(trackId);
                    selectAutomation(trackId, clipId, false);
                }
                beginAutomationMove(element, mouse_x);
                if (!shift && clickedSelected) dragCollapseOnClick_ = true;
            }
        } else if (id.rfind("aep:", 0) == 0) {
            beginAutomationPointDrag(id, mouse_x, mouse_y);
            event.StopPropagation();
        } else if (id.rfind("insert:", 0) == 0) {
            TrackId trackId = 0;
            std::uint64_t slotId = 0;
            if (parseInsertId(id, trackId, slotId)) {
                openSlotWindow(trackId, SlotMode::Plugins, slotId);
            }
            event.StopPropagation();
        } else if (id.rfind("editinst:", 0) == 0) {
            try {
                const Track* track = project_.findTrack(std::stoull(id.substr(9)));
                if (track && track->instrument) {
                    if (!engine_.openPluginEditor(track->instrument->id)) {
                        showToast("Plugin editor unavailable");
                    }
                }
            } catch (...) {
            }
            event.StopPropagation();
        } else if (id.rfind("editplugin:", 0) == 0) {
            TrackId trackId = 0;
            std::uint64_t slotId = 0;
            if (parseChainId(id, trackId, slotId)) {
                if (!engine_.openPluginEditor(slotId)) {
                    showToast("Plugin editor unavailable");
                }
            }
            event.StopPropagation();
        } else if (id.rfind("track:", 0) == 0) {
            try {
                selectTrack(std::stoull(id.substr(6)));
            } catch (...) {
            }
        } else if (id == "track-rows") {
            Rml::Element* target = event.GetTargetElement();
            bool on_header_or_clip = false;
            for (Rml::Element* e = target; e; e = e->GetParentNode()) {
                const Rml::String& eid = e->GetId();
                if (eid.rfind("track:", 0) == 0 || eid.rfind("clip:", 0) == 0 ||
                    eid.rfind("auto:", 0) == 0) {
                    on_header_or_clip = true;
                    break;
                }
            }
            if (!on_header_or_clip && dragMode_ == DragMode::None) {
                beginTimelineSelect(mouse_x, mouse_y);
            }
        }
    } else if (type == "mousemove") {
        const float move_x = event.GetParameter<float>("mouse_x", 0.0f);
        const float move_y = event.GetParameter<float>("mouse_y", 0.0f);
        const bool move_alt = altHeld();
        if (keyboardDragging_) {
            dragKeyboardTo(event.GetTargetElement());
            event.StopPropagation();
        } else if (dragMode_ == DragMode::MidiMove || dragMode_ == DragMode::MidiResizeLeft ||
            dragMode_ == DragMode::MidiResizeRight) {
            updateNoteDrag(move_x, move_y, !move_alt);
        } else if (dragMode_ == DragMode::SelectBox) {
            updateBoxSelect(move_x, move_y);
        } else if (dragMode_ == DragMode::TimelineSelect) {
            updateTimelineSelect(move_x, move_y);
        } else if (dragMode_ == DragMode::TimelineScroll) {
            updateTimelineScrollDrag(move_x);
            event.StopPropagation();
        } else if (dragMode_ == DragMode::NoteVelocity) {
            updateNoteVelocityDrag(move_x);
            event.StopPropagation();
        } else if (dragMode_ == DragMode::ClipResizeLeft || dragMode_ == DragMode::ClipResizeRight) {
            updateClipResize(move_x, !move_alt);
        } else if (dragMode_ == DragMode::AutoResizeLeft ||
                   dragMode_ == DragMode::AutoResizeRight) {
            updateAutomationResize(move_x, !move_alt);
        } else if (dragMode_ == DragMode::AutoMove) {
            updateAutomationMove(move_x, !move_alt);
        } else if (dragMode_ == DragMode::AutoPoint) {
            updateAutomationPointDrag(move_x, move_y);
        } else if (dragMode_ == DragMode::WindowMove) {
            updateWindowDrag(move_x, move_y);
        } else if (dragMode_ == DragMode::Loop) {
            updateLoopDrag(move_x);
            event.StopPropagation();
        } else if (dragMode_ == DragMode::EditorSeek) {
            updateEditorSeek(move_x);
            event.StopPropagation();
        } else if (dragMode_ != DragMode::None) {
            updateDrag(move_x, move_y, !move_alt);
        } else if (Rml::Element* target = event.GetTargetElement()) {
            // Show the resize cursor when hovering a note's edge. The handles
            // that used to do this per-element are gone (they tripled the
            // note DOM), so drive the cursor from the pointer position.
            const Rml::String& target_id = target->GetId();
            if (target_id.rfind("note:", 0) == 0) {
                const bool resize = noteEdgeModeForId(target_id, move_x) != 0;
                if (target != cursorNoteElement_ || resize != cursorNoteResize_) {
                    target->SetProperty("cursor", resize ? "resize" : "move");
                    cursorNoteElement_ = target;
                    cursorNoteResize_ = resize;
                }
            }
        }
    } else if (type == "mouseup") {
        releaseKeyboardDrag();
        if (dragMode_ == DragMode::NoteVelocity) {
            endNoteVelocityDrag();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::MidiMove || dragMode_ == DragMode::MidiResizeLeft ||
            dragMode_ == DragMode::MidiResizeRight) {
            endNoteDrag();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::ClipResizeLeft || dragMode_ == DragMode::ClipResizeRight) {
            endClipResize();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::AutoResizeLeft || dragMode_ == DragMode::AutoResizeRight) {
            endAutomationResize();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::AutoMove) {
            endAutomationMove();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::AutoPoint) {
            endAutomationPointDrag();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::SelectBox) {
            endBoxSelect();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::TimelineSelect) {
            endTimelineSelect();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::WindowMove) {
            endWindowDrag();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::Loop) {
            endLoopDrag();
            event.StopPropagation();
            return;
        }
        if (dragMode_ == DragMode::EditorSeek) {
            dragMode_ = DragMode::None;
            event.StopPropagation();
            return;
        }
        Rml::Element* element = event.GetCurrentElement();
        const Rml::String id = element ? element->GetId() : Rml::String();

        if (id == "ctx:duplicateclip" || id == "ctx:duplicateauto") {
            duplicateSelection();
            hideContextMenu();
            event.StopPropagation();
            return;
        }
        if (id == "ctx:removeclip" || id == "ctx:removeauto") {
            removeSelection();
            hideContextMenu();
            event.StopPropagation();
            return;
        }
        if (id == "ctx:toggleplugin") {
            if (const PluginSlot* slot = findTrackPlugin(contextPluginTrack_, contextPluginSlot_)) {
                const bool enabled = project_.pluginEnabled(*slot);
                undo_.perform(std::make_unique<SetParamCommand>(
                    slot->enabledParam, enabled ? 0.0f : 1.0f,
                    enabled ? "Disable plugin" : "Enable plugin"));
            }
            hideContextMenu();
            event.StopPropagation();
            return;
        }
        if (id == "ctx:removenote") {
            const std::set<std::uint64_t> notes = contextNotes_;
            deleteNotes(notes);
            contextNotes_.clear();
            hideContextMenu();
            event.StopPropagation();
            return;
        }
        if (id == "ctx:duplicatetrack") {
            duplicateTrack(contextTrack_);
            hideContextMenu();
            event.StopPropagation();
            return;
        }
        if (id == "ctx:removetrack") {
            removeTrack(contextTrack_);
            hideContextMenu();
            event.StopPropagation();
            return;
        }
        if (id.rfind("ctx:color:", 0) == 0) {
            const std::size_t separator = id.find(':', 10);
            if (separator != Rml::String::npos) {
                try {
                    const TrackId trackId = std::stoull(id.substr(10, separator - 10));
                    const int color = std::stoi(id.substr(separator + 1));
                    const Track* track = project_.findTrack(trackId);
                    if (track && track->color != color) {
                        undo_.perform(std::make_unique<SetTrackColorCommand>(trackId, color));
                    }
                } catch (...) {
                }
            }
            hideContextMenu();
            event.StopPropagation();
            return;
        }
        if (id == "browser:audio") {
            removeInstrument(slotTrack_);
            event.StopPropagation();
            return;
        }
        if (id.rfind("browser:", 0) == 0) {
            try {
                addPluginToTrack(slotTrack_, static_cast<std::size_t>(std::stoull(id.substr(8))));
            } catch (...) {
            }
            event.StopPropagation();
            return;
        }
        if (id.rfind("instrumentx:", 0) == 0) {
            try {
                removeInstrument(std::stoull(id.substr(12)));
            } catch (...) {
            }
            event.StopPropagation();
            return;
        }
        if (id.rfind("chainup:", 0) == 0 || id.rfind("chaindown:", 0) == 0 ||
            id.rfind("chainx:", 0) == 0) {
            TrackId trackId = 0;
            std::uint64_t slotId = 0;
            if (parseChainId(id, trackId, slotId)) {
                if (id.rfind("chainup:", 0) == 0) {
                    movePlugin(trackId, slotId, -1);
                } else if (id.rfind("chaindown:", 0) == 0) {
                    movePlugin(trackId, slotId, 1);
                } else {
                    removePlugin(trackId, slotId);
                }
            }
            event.StopPropagation();
            return;
        }

        if (dragMode_ != DragMode::None) {
            endDrag();
        }
    } else if (type == "dblclick") {
        Rml::Element* current = event.GetCurrentElement();
        if (!current) return;
        const Rml::String& id = current->GetId();
        if (id.rfind("pan:", 0) == 0) {
            try {
                if (const Track* track = project_.findTrack(std::stoull(id.substr(4)))) {
                    if (project_.params().value(track->panParam) != 0.0f) {
                        undo_.perform(
                            std::make_unique<SetParamCommand>(track->panParam, 0.0f, "Centre pan"));
                    }
                }
            } catch (...) {
            }
            event.StopPropagation();
            return;
        }
        if (id.rfind("clip:", 0) == 0) {
            TrackId trackId = 0;
            ClipId clipId = 0;
            if (parseClipId(id, trackId, clipId)) {
                const Clip* clip = project_.findClip(trackId, clipId);
                if (clip && clip->type == ClipType::Midi) {
                    openPianoRoll(trackId, clipId);
                    event.StopPropagation();
                }
            }
        } else if (current == ruler_) {
            // Double-click inside an enabled loop clears it.
            if (project_.transport().loopEnabled.load()) {
                const float mouse_x = event.GetParameter<float>("mouse_x", 0.0f);
                const double beat = xToBeat(mouse_x - ruler_->GetAbsoluteLeft());
                const double start = project_.transport().loopStartBeats.load();
                const double end = project_.transport().loopEndBeats.load();
                if (beat >= start && beat <= end) {
                    clearLoop();
                    event.StopPropagation();
                }
            }
        } else if (current == prGrid_) {
            handleGridDoubleClick(event.GetTargetElement(),
                                  event.GetParameter<float>("mouse_x", 0.0f),
                                  event.GetParameter<float>("mouse_y", 0.0f));
            event.StopPropagation();
        } else if (id.rfind("aep:", 0) == 0) {
            handleAutomationPointClick(id);
            event.StopPropagation();
        } else if (id.rfind("auto:", 0) == 0) {
            TrackId trackId = 0;
            AutomationClipId clipId = 0;
            if (parseAutomationId(id, trackId, clipId)) {
                openAutomationEditor(trackId, clipId);
                event.StopPropagation();
            }
        } else if (current == autoEditorGrid_) {
            handleAutomationGridDoubleClick(event.GetParameter<float>("mouse_x", 0.0f),
                                            event.GetParameter<float>("mouse_y", 0.0f));
            event.StopPropagation();
        }
    }
}

} // namespace mxr
