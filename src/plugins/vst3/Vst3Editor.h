#pragma once

namespace Steinberg {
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

} // namespace mxr
