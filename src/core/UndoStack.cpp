#include "core/UndoStack.h"

#include <utility>

namespace mxr {

UndoStack::UndoStack(Project& project, std::size_t limit)
    : project_(project), limit_(limit == 0 ? 1 : limit) {}

void UndoStack::perform(CommandPtr cmd) {
    if (!cmd) return;

    cmd->apply(project_);
    undo_.push_back(std::move(cmd));
    undoSerials_.push_back(nextSerial_++);
    redo_.clear();
    redoSerials_.clear();

    while (undo_.size() > limit_) {
        undo_.pop_front();
        undoSerials_.pop_front();
    }
}

void UndoStack::undo() {
    if (undo_.empty()) return;

    CommandPtr cmd = std::move(undo_.back());
    undo_.pop_back();
    cmd->revert(project_);
    redo_.push_back(std::move(cmd));
    redoSerials_.push_back(undoSerials_.back());
    undoSerials_.pop_back();
}

void UndoStack::redo() {
    if (redo_.empty()) return;

    CommandPtr cmd = std::move(redo_.back());
    redo_.pop_back();
    cmd->apply(project_);
    undo_.push_back(std::move(cmd));
    undoSerials_.push_back(redoSerials_.back());
    redoSerials_.pop_back();
}

void UndoStack::clear() {
    undo_.clear();
    redo_.clear();
    undoSerials_.clear();
    redoSerials_.clear();
}

std::string UndoStack::nextUndoName() const {
    return undo_.empty() ? std::string{} : undo_.back()->name();
}

std::string UndoStack::nextRedoName() const {
    return redo_.empty() ? std::string{} : redo_.back()->name();
}

} // namespace mxr
