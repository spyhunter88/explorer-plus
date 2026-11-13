#pragma once
// Port theo dõi thay đổi thư mục (ReadDirectoryChangesW / FSEvents).
// Xem docs/ARCHITECTURE.md §8.2.

#include <cstdint>
#include <functional>
#include <vector>

#include "model/Path.h"

enum class ChangeKind : uint8_t { Added, Removed, Modified, Renamed };

struct FileChange {
    ChangeKind kind = ChangeKind::Modified;
    Utf8       name;      // tên trong thư mục được theo dõi
    Utf8       oldName;   // chỉ dùng khi kind == Renamed
};

struct ChangeBatch {
    Path                    dir;
    std::vector<FileChange> changes;
    // OS báo mất sự kiện (tràn bộ đệm, MustScanSubDirs) → Core phải liệt kê lại toàn bộ.
    bool                    overflow = false;
};

using WatchId = uint64_t;

class IDirectoryWatcher {
public:
    virtual ~IDirectoryWatcher() = default;

    // onChange được gọi trên luồng watcher (KHÔNG phải UI thread). Core tự PostToUI.
    // Platform không cần debounce; Core gộp sự kiện (~100ms).
    virtual WatchId Watch(const Path& dir, std::function<void(ChangeBatch)> onChange) = 0;

    // Sau khi Unwatch trả về, onChange của id đó không còn được gọi.
    virtual void Unwatch(WatchId id) = 0;
};
