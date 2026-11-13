#include "win32/Win32Watcher.h"

#include <vector>

#include "win32/Win32Util.h"

using namespace win32;

namespace {

constexpr ULONG_PTR kWakeKey = 0;   // các WatchId bắt đầu từ 1
constexpr DWORD kBufferBytes = 64 * 1024;   // tối đa cho ổ mạng
constexpr DWORD kNotifyFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
                                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;

void ParseNotifications(const std::vector<DWORD>& buffer, DWORD bytes, ChangeBatch& batch) {
    const auto* base = reinterpret_cast<const BYTE*>(buffer.data());
    size_t offset = 0;
    Utf8 pendingOldName;
    for (;;) {
        const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(base + offset);
        const Utf8 name = Narrow(std::wstring_view(info->FileName, info->FileNameLength / sizeof(wchar_t)));
        switch (info->Action) {
        case FILE_ACTION_ADDED:
            batch.changes.push_back({ChangeKind::Added, name, {}});
            break;
        case FILE_ACTION_REMOVED:
            batch.changes.push_back({ChangeKind::Removed, name, {}});
            break;
        case FILE_ACTION_MODIFIED:
            batch.changes.push_back({ChangeKind::Modified, name, {}});
            break;
        case FILE_ACTION_RENAMED_OLD_NAME:
            pendingOldName = name;
            break;
        case FILE_ACTION_RENAMED_NEW_NAME:
            batch.changes.push_back({ChangeKind::Renamed, name, std::move(pendingOldName)});
            pendingOldName.clear();
            break;
        default:
            break;
        }
        if (info->NextEntryOffset == 0) break;
        offset += info->NextEntryOffset;
        if (offset >= bytes) break;
    }
}

} // namespace

struct Win32Watcher::Entry {
    Path                             dir;
    std::function<void(ChangeBatch)> onChange;
    UniqueHandle                     handle;
    OVERLAPPED                       overlapped{};
    std::vector<DWORD>               buffer = std::vector<DWORD>(kBufferBytes / sizeof(DWORD));   // căn DWORD
    bool                             pending = false;   // có ReadDirectoryChangesW đang chờ
    bool                             removed = false;   // đã Unwatch, chờ I/O huỷ xong để giải phóng
};

Win32Watcher::Win32Watcher() {
    port_ = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    thread_ = std::thread([this] { ThreadLoop(); });
}

Win32Watcher::~Win32Watcher() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        std::vector<WatchId> idle;
        for (auto& [id, e] : entries_) {
            e->removed = true;
            if (e->pending) CancelIoEx(e->handle.Get(), &e->overlapped);
            else idle.push_back(id);
        }
        for (WatchId id : idle) CloseAndErase(id);
    }
    PostQueuedCompletionStatus(port_, 0, kWakeKey, nullptr);
    if (thread_.joinable()) thread_.join();
    CloseHandle(port_);
}

WatchId Win32Watcher::Watch(const Path& dir, std::function<void(ChangeBatch)> onChange) {
    auto entry = std::make_unique<Entry>();
    entry->dir = dir;
    entry->onChange = std::move(onChange);
    // FILE_SHARE_DELETE: không chặn người khác xoá/đổi tên thư mục đang theo dõi.
    entry->handle = UniqueHandle(CreateFileW(ToNativePath(dir).c_str(), FILE_LIST_DIRECTORY,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                                             nullptr));
    WatchId id;
    bool ok = false;
    {
        std::lock_guard lock(mutex_);
        id = nextId_++;
        Entry& e = *entry;
        entries_.emplace(id, std::move(entry));
        if (e.handle.Valid() && CreateIoCompletionPort(e.handle.Get(), port_, static_cast<ULONG_PTR>(id), 0))
            ok = IssueRead(e);
    }
    // Không theo dõi được → báo ngay (trên luồng watcher) để Core liệt kê lại và thấy lỗi.
    if (!ok) PostQueuedCompletionStatus(port_, 0, static_cast<ULONG_PTR>(id), nullptr);
    return id;
}

void Win32Watcher::Unwatch(WatchId id) {
    {
        std::lock_guard lock(mutex_);
        auto it = entries_.find(id);
        if (it == entries_.end()) return;
        Entry& e = *it->second;
        e.removed = true;
        if (e.pending) CancelIoEx(e.handle.Get(), &e.overlapped);   // luồng watcher giải phóng khi I/O huỷ xong
        else CloseAndErase(id);
    }
    // Chờ callback đang chạy (nếu có) kết thúc.
    std::lock_guard wait(callbackMutex_);
}

bool Win32Watcher::IssueRead(Entry& e) {
    e.overlapped = OVERLAPPED{};
    e.pending = ReadDirectoryChangesW(e.handle.Get(), e.buffer.data(), kBufferBytes, FALSE, kNotifyFilter, nullptr,
                                      &e.overlapped, nullptr) != FALSE;
    return e.pending;
}

void Win32Watcher::CloseAndErase(WatchId id) {
    auto it = entries_.find(id);
    if (it == entries_.end()) return;
    it->second->handle.Reset();
    entries_.erase(it);
}

void Win32Watcher::ThreadLoop() {
    for (;;) {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        OVERLAPPED* ov = nullptr;
        const BOOL ok = GetQueuedCompletionStatus(port_, &bytes, &key, &ov, INFINITE);
        if (!ok && ov == nullptr && key == kWakeKey && GetLastError() == ERROR_ABANDONED_WAIT_0) return;

        std::function<void(ChangeBatch)> callback;
        ChangeBatch batch;
        const WatchId id = static_cast<WatchId>(key);
        {
            std::lock_guard lock(mutex_);
            if (key == kWakeKey) {
                if (stopping_ && entries_.empty()) return;
                continue;
            }
            auto it = entries_.find(id);
            if (it == entries_.end()) {
                if (stopping_ && entries_.empty()) return;
                continue;
            }
            Entry& e = *it->second;
            if (ov != nullptr) e.pending = false;   // lần đọc này đã hoàn tất (thành công, lỗi hoặc bị huỷ)
            if (e.removed) {
                if (!e.pending) CloseAndErase(id);
                if (stopping_ && entries_.empty()) return;
                continue;
            }

            batch.dir = e.dir;
            if (ov != nullptr && ok && bytes > 0) {
                ParseNotifications(e.buffer, bytes, batch);
                IssueRead(e);
            } else if (ov != nullptr && ok) {
                batch.overflow = true;   // tràn bộ đệm: mất sự kiện, vẫn theo dõi tiếp
                IssueRead(e);
            } else {
                // Không mở được thư mục, hoặc đọc lỗi (thư mục bị xoá, mất mạng...): ngừng theo dõi.
                batch.overflow = true;
            }
            if (!e.pending) e.handle.Reset();   // không theo dõi được nữa: nhả handle ngay
            callback = e.onChange;
        }

        std::lock_guard cbLock(callbackMutex_);
        {
            std::lock_guard lock(mutex_);
            auto it = entries_.find(id);
            if (it == entries_.end() || it->second->removed) continue;   // Unwatch chen vào
        }
        callback(std::move(batch));
    }
}
