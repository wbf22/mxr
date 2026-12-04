#include "plugins/clap/ClapEditor.h"

namespace mxr {

ClapEditor* createClapEditor(const clap_plugin_t*, const clap_plugin_gui_t*) { return nullptr; }

void destroyClapEditor(ClapEditor*) {}

bool showClapEditor(ClapEditor*) { return false; }

void hideClapEditor(ClapEditor*) {}

bool isClapEditorVisible(const ClapEditor*) { return false; }

void resizeClapEditorParent(ClapEditor*, std::uint32_t, std::uint32_t) {}

bool clapEditorAvailable() { return false; }

void pollClapEditorEvents() {}

} // namespace mxr
