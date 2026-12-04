#pragma once

#include <cstdint>
#include <functional>

#include "engine/AudioNode.h"

namespace mxr {

// Decodes a chunk of a raw MIDI byte stream into note, pitch-bend and
// control-change events, honoring running status. `runningStatus` is carried
// across calls (initialize to 0 and keep it alive for the lifetime of the
// connection). System (0xF0) messages are dropped.
inline void parseMidiBytes(int& runningStatus, const std::uint8_t* data, int length,
                           const std::function<void(const MidiEvent&)>& callback) {
    int index = 0;
    int running = runningStatus;
    while (index < length) {
        const std::uint8_t byte = data[index];
        if (byte & 0x80) {
            running = byte;
            ++index;
        }
        if (running == 0) break;

        const std::uint8_t command = running & 0xF0;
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
        } else if (command == 0xB0) {
            event.type = MidiEvent::Type::ControlChange;
            event.controller = d1;
            event.value = d2;
        } else if (command == 0xE0) {
            event.type = MidiEvent::Type::PitchBend;
            event.value = d1 | (d2 << 7); // LSB then MSB
        } else {
            continue;
        }
        callback(event);
    }
    runningStatus = running;
}

} // namespace mxr
