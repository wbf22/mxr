#pragma once

#include <memory>
#include <string>

namespace mxr {

class Project;

class Command {
public:
    virtual ~Command() = default;

    virtual void apply(Project& project) = 0;
    virtual void revert(Project& project) = 0;
    virtual std::string name() const = 0;
};

using CommandPtr = std::unique_ptr<Command>;

} // namespace mxr
