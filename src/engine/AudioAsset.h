#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mxr {

struct AudioClipData {
    double sampleRate = 48000.0;
    int channels = 2;
    std::vector<float> samples;

    std::size_t frameCount() const {
        return channels > 0 ? samples.size() / static_cast<std::size_t>(channels) : 0;
    }
};

class AssetLibrary {
public:
    std::shared_ptr<const AudioClipData> get(const std::string& key) const;
    bool loadFile(const std::string& path, double targetSampleRate);
    std::string createTone(double seconds, double frequency, double sampleRate);
    void add(const std::string& key, std::shared_ptr<const AudioClipData> data);
    double durationSeconds(const std::string& key) const;
    // Drops every asset whose key is not in `keep`. Render plans hold their
    // own shared_ptrs, so buffers still playing are freed only once retired.
    void retainOnly(const std::unordered_set<std::string>& keep);
    std::size_t size() const { return assets_.size(); }

private:
    std::unordered_map<std::string, std::shared_ptr<const AudioClipData>> assets_;
};

} // namespace mxr
