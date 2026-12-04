#pragma once

#include <cstdint>

#include "clap/clap.h"

namespace mxr {

class ClapEditor;

// Owns a CLAP plugin's native editor window. All functions must be called from
// the control/UI thread.
ClapEditor* createClapEditor(const clap_plugin_t* plugin, const clap_plugin_gui_t* gui);
void destroyClapEditor(ClapEditor* editor);
bool showClapEditor(ClapEditor* editor);
void hideClapEditor(ClapEditor* editor);
bool isClapEditorVisible(const ClapEditor* editor);

// Resizes the host-side parent window only (used when the plugin asks the host
// to resize). Does not call clap_plugin_gui::set_size.
void resizeClapEditorParent(ClapEditor* editor, std::uint32_t width, std::uint32_t height);

// Whether native CLAP editor hosting is implemented on this platform.
bool clapEditorAvailable();

// Services editor event dispatch (X11 run loop on Linux). Call once per frame
// from the control thread.
void pollClapEditorEvents();

} // namespace mxr
