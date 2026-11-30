#include "engine/MidiInput.h"

namespace mxr {

struct MidiInputImpl {};

MidiInput::MidiInput() : impl_(std::make_unique<MidiInputImpl>()) {}

MidiInput::~MidiInput() = default;

bool MidiInput::start(Callback /*callback*/) {
    return false;
}

void MidiInput::stop() {}

} // namespace mxr
