#pragma once
// Lịch sử hoàn tác (Ctrl+Z) thao tác file của một cửa sổ: di chuyển, đổi tên, đưa vào Thùng rác.
// Như File Explorer từ Windows Vista: nhớ tối đa 32 thao tác gần nhất, thao tác cũ nhất bị bỏ khi đầy; mất khi đóng
// cửa sổ. Thuần dữ liệu — AppController ghi lại và chạy hoàn tác (xem AppController::Undo).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "JobQueue.h"   // JobItemDone

enum class UndoKind : uint8_t { Move, Rename, Trash };

struct UndoEntry {
    UndoKind                 kind = UndoKind::Move;
    std::vector<JobItemDone> items;   // from = chỗ cũ; to = chỗ hiện tại (Trash: chỗ trong Thùng rác)
};

class UndoHistory {
public:
    static constexpr size_t kDefaultLimit = 32;

    explicit UndoHistory(size_t limit = kDefaultLimit) : limit_(limit == 0 ? 1 : limit) {}

    void Push(UndoEntry entry);          // entry không có mục nào: bỏ qua
    std::optional<UndoEntry> Pop();      // thao tác gần nhất
    const UndoEntry* Peek() const { return entries_.empty() ? nullptr : &entries_.back(); }
    size_t Size() const { return entries_.size(); }
    size_t Limit() const { return limit_; }
    void Clear() { entries_.clear(); }

private:
    size_t                limit_;
    std::deque<UndoEntry> entries_;   // cũ → mới
};
