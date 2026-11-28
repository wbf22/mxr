#include "core/ParameterStore.h"

#include <utility>

namespace mxr {

ParamId ParameterStore::create(std::string name, ParamType type, ParamRange range, float defaultValue) {
    const ParamId id = static_cast<ParamId>(params_.size()) + 1;

    Param p;
    p.id = id;
    p.name = std::move(name);
    p.type = type;
    p.range = range;
    p.defaultValue = clampf(defaultValue, range.min, range.max);
    p.value = p.defaultValue;

    params_.push_back(std::move(p));
    return id;
}

Param* ParameterStore::find(ParamId id) {
    if (id == kInvalidParamId || id > params_.size()) return nullptr;
    return &params_[static_cast<std::size_t>(id - 1)];
}

const Param* ParameterStore::find(ParamId id) const {
    if (id == kInvalidParamId || id > params_.size()) return nullptr;
    return &params_[static_cast<std::size_t>(id - 1)];
}

float ParameterStore::value(ParamId id) const {
    const Param* p = find(id);
    return p ? p->value : 0.0f;
}

void ParameterStore::setValue(ParamId id, float value) {
    Param* p = find(id);
    if (!p) return;
    p->value = clampf(value, p->range.min, p->range.max);
}

} // namespace mxr
