#include "plugins/vst3/Vst3Editor.h"

namespace mxr {

Vst3Editor* createVst3Editor(Steinberg::Vst::IEditController* /*controller*/) {
    return nullptr;
}

void destroyVst3Editor(Vst3Editor* /*editor*/) {}

bool showVst3Editor(Vst3Editor* /*editor*/) {
    return false;
}

void hideVst3Editor(Vst3Editor* /*editor*/) {}

void pollVst3EditorEvents() {}

Steinberg::FUnknown* vst3PluginFactoryContext() {
    return nullptr;
}

} // namespace mxr
