#pragma once
// IDirectoryWatcher cho Windows: ReadDirectoryChangesW + một I/O completion port, một luồng.
// Xem docs/ARCHITECTURE.md §8.2.
//
// - Callback chạy trên luồng watcher.
// - Không mở được thư mục, hoặc thư mục đang theo dõi bị xoá / handle hỏng → gửi một
//   ChangeBatch có overflow = true rồi ngừng theo dõi id đó (Core sẽ liệt kê lại và thấy lỗi).
// - Tràn bộ đệm (quá nhiều thay đổi) → ChangeBatch overflow = true, tiếp tục theo dõi.

#include <windows.h>

#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "ports/IDirectoryWatcher.h"

class Win32Watcher final : public IDirectoryWatcher {
public:
    Win32Watcher();
    ~Win32Watcher() override;

    Win32Watcher(const Win32Watcher&) = delete;
    Win32Watcher& operator=(const Win32Watcher&) = delete;

    WatchId Watch(const Path& dir, std::function<void(ChangeBatch)> onChange) override;
    void    Unwatch(WatchId id) override;

private:
    struct Entry;

    void ThreadLoop();
    bool IssueRead(Entry& entry);       // gọi khi đang giữ mutex_
    void CloseAndErase(WatchId id);     // gọi khi đang giữ mutex_

    HANDLE port_ = nullptr;
    std::mutex mutex_;
    // Giữ trong suốt lúc gọi callback. Unwatch chờ khoá này để bảo đảm
    // "sau khi Unwatch trả về, callback không còn chạy". Đệ quy: cho phép Unwatch từ trong callback.
    std::recursive_mutex callbackMutex_;
    std::unordered_map<WatchId, std::unique_ptr<Entry>> entries_;
    WatchId nextId_ = 1;
    bool stopping_ = false;
    std::thread thread_;
};
