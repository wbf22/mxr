#pragma once

#include <string>
#include <utility>
#include <vector>

#include "core/Command.h"

namespace mxr {

class CompoundCommand : public Command {
public:
    explicit CompoundCommand(std::string label) : label_(std::move(label)) {}

    void add(CommandPtr command) { commands_.push_back(std::move(command)); }

    void apply(Project& project) override {
        for (CommandPtr& command : commands_) {
            command->apply(project);
        }
    }

    void revert(Project& project) override {
        for (auto it = commands_.rbegin(); it != commands_.rend(); ++it) {
            (*it)->revert(project);
        }
    }

    std::string name() const override { return label_; }

private:
    std::vector<CommandPtr> commands_;
    std::string label_;
};

} // namespace mxr
