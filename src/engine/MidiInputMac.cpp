#include "engine/MidiInput.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>

#include <cstdio>
#include <set>
#include <utility>

namespace mxr {
namespace {

void handleBytes(const MidiInput::Callback& callback, const UInt8* data, int length) {
    int index = 0;
    int running = 0;
    while (index < length) {
        const UInt8 byte = data[index];
        if (byte & 0x80) {
            running = byte;
            ++index;
        }
        if (running == 0) break;

        const UInt8 command = running & 0xF0;
        if (command == 0xF0) { // system message: unsupported, drop
            running = 0;
            break;
        }

        const int dataLength = (command == 0xC0 || command == 0xD0) ? 1 : 2;
        if (index + dataLength > length) break;

        const int d1 = data[index];
        const int d2 = dataLength == 2 ? data[index + 1] : 0;
        index += dataLength;

        MidiEvent event;
        event.channel = running & 0x0F;
        if (command == 0x90 && d2 > 0) {
            event.type = MidiEvent::Type::NoteOn;
            event.pitch = d1;
            event.velocity = static_cast<float>(d2) / 127.0f;
        } else if (command == 0x80 || (command == 0x90 && d2 == 0)) {
            event.type = MidiEvent::Type::NoteOff;
            event.pitch = d1;
            event.velocity = 0.0f;
        } else {
            continue;
        }
        callback(event);
    }
}

} // namespace

struct MidiInputImpl {
    MidiInput::Callback callback;
    MIDIClientRef client = 0;
    MIDIPortRef port = 0;
    std::set<MIDIEndpointRef> connected;

    void connectAll() {
        const ItemCount count = MIDIGetNumberOfSources();
        for (ItemCount i = 0; i < count; ++i) {
            const MIDIEndpointRef source = MIDIGetSource(i);
            if (source == 0 || connected.count(source)) continue;
            if (MIDIPortConnectSource(port, source, nullptr) == noErr) {
                connected.insert(source);
            }
        }
    }
};

namespace {

void readProc(const MIDIPacketList* packetList, void* refCon, void* /*srcConn*/) {
    auto* impl = static_cast<MidiInputImpl*>(refCon);
    if (!impl || !impl->callback) return;

    const MIDIPacket* packet = &packetList->packet[0];
    for (UInt32 i = 0; i < packetList->numPackets; ++i) {
        handleBytes(impl->callback, packet->data, static_cast<int>(packet->length));
        packet = MIDIPacketNext(packet);
    }
}

void notifyProc(const MIDINotification* message, void* refCon) {
    auto* impl = static_cast<MidiInputImpl*>(refCon);
    if (!impl) return;
    if (message->messageID == kMIDIMsgSetupChanged) {
        impl->connected.clear();
        impl->connectAll();
    }
}

} // namespace

MidiInput::MidiInput() : impl_(std::make_unique<MidiInputImpl>()) {}

MidiInput::~MidiInput() {
    stop();
}

bool MidiInput::start(Callback callback) {
    impl_->callback = std::move(callback);

    if (MIDIClientCreate(CFSTR("mxr"), &notifyProc, impl_.get(), &impl_->client) != noErr) {
        return false;
    }
    if (MIDIInputPortCreate(impl_->client, CFSTR("mxr input"), &readProc, impl_.get(),
                            &impl_->port) != noErr) {
        MIDIClientDispose(impl_->client);
        impl_->client = 0;
        return false;
    }
    impl_->connectAll();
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
    impl_->connected.clear();
}

} // namespace mxr
