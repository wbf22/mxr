#pragma once

#include <cstddef>
#include <cstdint>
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

    // Identifies the project state the stack is at: each performed command gets
    // a unique serial, and the version is the serial of the newest applied one
    // (0 when none). Undoing back to a saved state restores its version, so
    // comparing against the version at save time tells whether there are
    // unsaved edits.
    std::uint64_t version() const { return undoSerials_.empty() ? 0 : undoSerials_.back(); }

private:
    Project& project_;
    std::deque<CommandPtr> undo_;
    std::deque<CommandPtr> redo_;
    std::deque<std::uint64_t> undoSerials_;
    std::deque<std::uint64_t> redoSerials_;
    std::uint64_t nextSerial_ = 1;
    std::size_t limit_;
};

} // namespace mxr
