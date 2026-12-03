#include "engine/MidiInput.h"

namespace mxr {

struct MidiInputImpl {
    std::string currentId;
};

MidiInput::MidiInput() : impl_(std::make_unique<MidiInputImpl>()) {}

MidiInput::~MidiInput() = default;

std::vector<MidiDeviceInfo> MidiInput::listDevices() {
    return {};
}

bool MidiInput::start(Callback /*callback*/, const std::string& /*deviceId*/) {
    return false;
}

void MidiInput::stop() {}

const std::string& MidiInput::currentDevice() const {
    return impl_->currentId;
}

} // namespace mxr
