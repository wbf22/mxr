#include "engine/MidiInput.h"
#include "engine/MidiParser.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace mxr {
namespace {

constexpr const char* kSoundDir = "/dev/snd";
constexpr const char* kProcAsoundDir = "/proc/asound";

std::string cardName(int card) {
    std::ifstream file(std::string(kProcAsoundDir) + "/card" + std::to_string(card) + "/id");
    std::string name;
    if (file) std::getline(file, name);
    return name;
}

std::string portName(int card, int device) {
    std::ifstream file(std::string(kProcAsoundDir) + "/card" + std::to_string(card) + "/midi" +
                       std::to_string(device));
    std::string name;
    if (file) std::getline(file, name);
    if (!name.empty()) return name;
    const std::string fallback = cardName(card);
    if (!fallback.empty()) return fallback;
    return "MIDI " + std::to_string(card) + ":" + std::to_string(device);
}

} // namespace

struct MidiInputImpl {
    MidiInput::Callback callback;
    std::string currentId;
    int fd = -1;
    std::atomic<bool> running{false};
    std::thread thread;

    void close() {
        running.store(false, std::memory_order_release);
        if (thread.joinable()) thread.join();
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        currentId.clear();
    }

    void worker() {
        int runningStatus = 0;
        std::uint8_t buffer[256];
        while (running.load(std::memory_order_acquire)) {
            pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN;
            const int ready = ::poll(&pfd, 1, 100);
            if (ready <= 0) continue;

            const ssize_t got = ::read(fd, buffer, sizeof(buffer));
            if (got <= 0) {
                if (got < 0 && (errno == EAGAIN || errno == EINTR)) continue;
                break;
            }
            if (callback) parseMidiBytes(runningStatus, buffer, static_cast<int>(got), callback);
        }
    }
};

std::vector<MidiDeviceInfo> MidiInput::listDevices() {
    std::vector<MidiDeviceInfo> devices;
    DIR* dir = ::opendir(kSoundDir);
    if (!dir) return devices;

    while (const dirent* entry = ::readdir(dir)) {
        const std::string name = entry->d_name;
        int card = 0;
        int device = 0;
        if (std::sscanf(name.c_str(), "midiC%dD%d", &card, &device) != 2) continue;
        MidiDeviceInfo info;
        info.id = std::string(kSoundDir) + "/" + name;
        info.name = portName(card, device);
        devices.push_back(std::move(info));
    }
    ::closedir(dir);

    std::sort(devices.begin(), devices.end(),
              [](const MidiDeviceInfo& a, const MidiDeviceInfo& b) { return a.id < b.id; });
    return devices;
}

MidiInput::MidiInput() : impl_(std::make_unique<MidiInputImpl>()) {}

MidiInput::~MidiInput() {
    stop();
}

bool MidiInput::start(Callback callback, const std::string& deviceId) {
    impl_->close();
    impl_->callback = std::move(callback);

    std::string path = deviceId;
    if (path.empty()) {
        const std::vector<MidiDeviceInfo> devices = MidiInput::listDevices();
        if (devices.empty()) return false;
        path = devices.front().id;
    }

    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        std::printf("mxr: failed to open MIDI device %s\n", path.c_str());
        return false;
    }

    impl_->fd = fd;
    impl_->currentId = path;
    impl_->running.store(true, std::memory_order_release);
    impl_->thread = std::thread([impl = impl_.get()] { impl->worker(); });
    return true;
}

void MidiInput::stop() {
    impl_->close();
}

const std::string& MidiInput::currentDevice() const {
    return impl_->currentId;
}

} // namespace mxr
