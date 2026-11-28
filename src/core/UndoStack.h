#pragma once

#include <cstddef>
#include <deque>
#include <string>

#include "core/Command.h"

namespace mxr {

class Project;

class UndoStack {
public:
    explicit UndoStack(Project& project, std::size_t limit = 256);

    void perform(CommandPtr cmd);

    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }

    void undo();
    void redo();
    void clear();

    std::string nextUndoName() const;
    std::string nextRedoName() const;

    std::size_t undoDepth() const { return undo_.size(); }
    std::size_t redoDepth() const { return redo_.size(); }

private:
    Project& project_;
    std::deque<CommandPtr> undo_;
    std::deque<CommandPtr> redo_;
    std::size_t limit_;
};

} // namespace mxr
