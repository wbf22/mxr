#pragma once

#include <cstdint>
#include <string>

namespace mxr {

using ParamId = std::uint64_t;

inline constexpr ParamId kInvalidParamId = 0;

enum class ParamType { Float, Int, Bool };

struct ParamRange {
    float min = 0.0f;
    float max = 1.0f;
};

struct Param {
    ParamId id = kInvalidParamId;
    std::string name;
    ParamType type = ParamType::Float;
    ParamRange range{};
    float defaultValue = 0.0f;
    float value = 0.0f;
    bool automated = false;
};

inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

} // namespace mxr
