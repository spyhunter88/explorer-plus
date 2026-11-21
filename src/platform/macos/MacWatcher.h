#pragma once
// IDirectoryWatcher cho macOS: một FSEventStream cho mỗi thư mục (kFSEventStreamCreateFlagFileEvents), mọi
// stream chạy trên một dispatch queue tuần tự. Xem docs/ARCHITECTURE.md §8.2.
//
// - Callback chạy trên dispatch queue của watcher (không phải main thread).
// - FSEvents theo dõi cả cây con; chỉ sự kiện của mục con TRỰC TIẾP được chuyển đi.
// - Không mở được thư mục / thư mục bị xoá hoặc đổi tên (kFSEventStreamEventFlagRootChanged) → một
//   ChangeBatch overflow = true rồi ngừng theo dõi id đó (Core liệt kê lại và thấy lỗi).
// - Mất sự kiện (MustScanSubDirs, UserDropped, KernelDropped) → overflow = true, tiếp tục theo dõi.
// - Thư mục ảo "mac:computer" theo dõi /Volumes (gắn / tháo ổ); "mac:tag:*" không có sự kiện (F5 để làm mới).
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "ports/IDirectoryWatcher.h"

class MacWatcher final : public IDirectoryWatcher {
public:
    MacWatcher();
    ~MacWatcher() override;

    MacWatcher(const MacWatcher&) = delete;
    MacWatcher& operator=(const MacWatcher&) = delete;

    WatchId Watch(const Path& dir, std::function<void(ChangeBatch)> onChange) override;
    void    Unwatch(WatchId id) override;

    struct Entry;   // public để callback C của FSEvents dùng được; chi tiết nằm trong MacWatcher.mm
    void Deliver(WatchId id, const ChangeBatch& batch, bool stop);   // chạy trên queue của watcher

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
