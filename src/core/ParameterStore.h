#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "core/Param.h"

namespace mxr {

class ParameterStore {
public:
    ParamId create(std::string name, ParamType type, ParamRange range, float defaultValue);

    Param* find(ParamId id);
    const Param* find(ParamId id) const;

    float value(ParamId id) const;
    void setValue(ParamId id, float value);

    void clear() { params_.clear(); }

    std::size_t size() const { return params_.size(); }
    const std::vector<Param>& all() const { return params_; }

private:
    std::vector<Param> params_;
};

} // namespace mxr
