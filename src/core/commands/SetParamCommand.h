#pragma once

#include "core/Command.h"
#include "core/Project.h"

namespace mxr {

class SetParamCommand : public Command {
public:
    SetParamCommand(ParamId id, float newValue, std::string label = "Set param")
        : id_(id), newValue_(newValue), label_(std::move(label)) {}

    void apply(Project& project) override {
        Param* p = project.params().find(id_);
        if (!p) return;
        oldValue_ = p->value;
        project.params().setValue(id_, newValue_);
        project.markChanged();
    }

    void revert(Project& project) override {
        project.params().setValue(id_, oldValue_);
        project.markChanged();
    }

    std::string name() const override { return label_; }

private:
    ParamId id_;
    float newValue_;
    float oldValue_ = 0.0f;
    std::string label_;
};

} // namespace mxr
