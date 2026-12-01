#pragma once

namespace Steinberg {
class FUnknown;
namespace Vst {
class IEditController;
}
} // namespace Steinberg

namespace mxr {

class Vst3Editor;

// Owns a plugin's native editor window. All functions must be called from the
// control/UI thread.
Vst3Editor* createVst3Editor(Steinberg::Vst::IEditController* controller);
void destroyVst3Editor(Vst3Editor* editor);
bool showVst3Editor(Vst3Editor* editor);
void hideVst3Editor(Vst3Editor* editor);

// Services editor event dispatch (X11 run loop on Linux). Call once per frame
// from the control thread; a no-op on platforms with their own event loop.
void pollVst3EditorEvents();

// Host context to pass to IPluginFactory3::setHostContext, or nullptr to use
// the default host application. On Linux this exposes the editor run loop.
Steinberg::FUnknown* vst3PluginFactoryContext();

} // namespace mxr
