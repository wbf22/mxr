#include "engine/MidiInput.h"
#include "engine/MidiParser.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace mxr {
namespace {

std::string cfToString(CFStringRef ref) {
    if (!ref) return {};
    const CFIndex length = CFStringGetLength(ref);
    const CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(maxSize), '\0');
    if (!CFStringGetCString(ref, out.data(), maxSize, kCFStringEncodingUTF8)) return {};
    out.resize(std::strlen(out.c_str()));
    return out;
}

std::string endpointName(MIDIEndpointRef endpoint) {
    CFStringRef name = nullptr;
    if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &name) == noErr && name) {
        std::string result = cfToString(name);
        CFRelease(name);
        if (!result.empty()) return result;
    }
    if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyName, &name) == noErr && name) {
        std::string result = cfToString(name);
        CFRelease(name);
        if (!result.empty()) return result;
    }
    return "MIDI Device";
}

std::string endpointId(MIDIEndpointRef endpoint) {
    SInt32 uniqueId = 0;
    if (MIDIObjectGetIntegerProperty(endpoint, kMIDIPropertyUniqueID, &uniqueId) == noErr &&
        uniqueId != 0) {
        return std::to_string(uniqueId);
    }
    return "name:" + endpointName(endpoint);
}

} // namespace

struct MidiInputImpl {
    MidiInput::Callback callback;
    std::string selectedId;
    std::string currentId;
    int runningStatus = 0;
    MIDIClientRef client = 0;
    MIDIPortRef port = 0;

    void connect() {
        if (!port) return;
        const ItemCount count = MIDIGetNumberOfSources();
        for (ItemCount i = 0; i < count; ++i) {
            const MIDIEndpointRef source = MIDIGetSource(i);
            if (source == 0) continue;
            const std::string id = endpointId(source);
            if (!selectedId.empty() && id != selectedId) continue;
            if (MIDIPortConnectSource(port, source, nullptr) == noErr) {
                currentId = id;
                return;
            }
        }
        // The requested device was not present: fall back to the first source.
        if (!selectedId.empty()) {
            selectedId.clear();
            connect();
            return;
        }
        currentId.clear();
    }
};

namespace {

void readProc(const MIDIPacketList* packetList, void* refCon, void* /*srcConn*/) {
    auto* impl = static_cast<MidiInputImpl*>(refCon);
    if (!impl || !impl->callback) return;

    const MIDIPacket* packet = &packetList->packet[0];
    for (UInt32 i = 0; i < packetList->numPackets; ++i) {
        parseMidiBytes(impl->runningStatus, packet->data, static_cast<int>(packet->length),
                       impl->callback);
        packet = MIDIPacketNext(packet);
    }
}

void notifyProc(const MIDINotification* message, void* refCon) {
    auto* impl = static_cast<MidiInputImpl*>(refCon);
    if (!impl) return;
    if (message->messageID == kMIDIMsgSetupChanged) {
        impl->connect();
    }
}

} // namespace

std::vector<MidiDeviceInfo> MidiInput::listDevices() {
    std::vector<MidiDeviceInfo> devices;
    const ItemCount count = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < count; ++i) {
        const MIDIEndpointRef source = MIDIGetSource(i);
        if (source == 0) continue;
        devices.push_back({endpointId(source), endpointName(source)});
    }
    return devices;
}

MidiInput::MidiInput() : impl_(std::make_unique<MidiInputImpl>()) {}

MidiInput::~MidiInput() {
    stop();
}

bool MidiInput::start(Callback callback, const std::string& deviceId) {
    impl_->callback = std::move(callback);
    impl_->selectedId = deviceId;

    if (MIDIClientCreate(CFSTR("mxr"), &notifyProc, impl_.get(), &impl_->client) != noErr) {
        return false;
    }
    if (MIDIInputPortCreate(impl_->client, CFSTR("mxr input"), &readProc, impl_.get(),
                            &impl_->port) != noErr) {
        MIDIClientDispose(impl_->client);
        impl_->client = 0;
        return false;
    }
    impl_->connect();
    std::printf("mxr: MIDI input sources found: %d\n", static_cast<int>(MIDIGetNumberOfSources()));
    return true;
}

void MidiInput::stop() {
    if (impl_->port) {
        MIDIPortDispose(impl_->port);
        impl_->port = 0;
    }
    if (impl_->client) {
        MIDIClientDispose(impl_->client);
        impl_->client = 0;
    }
    impl_->currentId.clear();
}

const std::string& MidiInput::currentDevice() const {
    return impl_->currentId;
}

} // namespace mxr
