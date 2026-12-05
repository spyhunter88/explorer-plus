#include "UndoHistory.h"

void UndoHistory::Push(UndoEntry entry) {
    if (entry.items.empty()) return;
    entries_.push_back(std::move(entry));
    while (entries_.size() > limit_) entries_.pop_front();
}

std::optional<UndoEntry> UndoHistory::Pop() {
    if (entries_.empty()) return std::nullopt;
    UndoEntry e = std::move(entries_.back());
    entries_.pop_back();
    return e;
}
