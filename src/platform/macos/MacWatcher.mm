#include "macos/MacWatcher.h"

#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>

#include <fcntl.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "macos/MacUtil.h"

namespace {

constexpr std::string_view kDataVolumePrefix = "/System/Volumes/Data";   // firmlink của volume dữ liệu

// Đường dẫn chuẩn của thư mục như FSEvents báo (đã theo symlink: /tmp → /private/tmp).
bool CanonicalPath(const Path& dir, std::string& out) {
    const int fd = open(dir.Str().c_str(), O_RDONLY | O_EVTONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[MAXPATHLEN];
    const bool ok = fcntl(fd, F_GETPATH, buf) != -1;
    close(fd);
    if (ok) out = buf;
    return ok;
}

std::string StripTrailingSlash(std::string s) {
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

int g_queueKey = 0;   // đánh dấu dispatch queue của watcher (dispatch_queue_set_specific)

} // namespace

struct MacWatcher::Entry {
    WatchId                          id = 0;
    Path                             dir;           // đường dẫn Core (ChangeBatch::dir)
    std::vector<Utf8>                keys;          // PathKey của các dạng đường dẫn có thể được báo
    std::function<void(ChangeBatch)> onChange;
    FSEventStreamRef                 stream = nullptr;
    bool                             volumes = false;   // "mac:computer": mọi thay đổi trong /Volumes → overflow
};

// Con trỏ `info` của FSEventStream: chỉ chứa id, tra lại Entry dưới mutex — stream đã bị huỷ thì không
// còn Entry, callback đến muộn bị bỏ qua. Giải phóng khi watcher bị huỷ (sau khi queue đã chạy hết).
struct CallbackInfo {
    MacWatcher* owner;
    WatchId     id;
};

struct MacWatcher::Impl {
    dispatch_queue_t queue = nullptr;
    std::mutex mutex;
    // Giữ trong suốt lúc gọi onChange. Unwatch chờ khoá này để bảo đảm "sau khi Unwatch trả về, callback
    // không còn chạy". Đệ quy: cho phép Unwatch từ trong callback.
    std::recursive_mutex callbackMutex;
    std::unordered_map<WatchId, std::unique_ptr<Entry>> entries;
    std::vector<std::unique_ptr<CallbackInfo>> infos;
    WatchId nextId = 1;
    bool stopping = false;

    bool OnQueue() const { return dispatch_get_specific(&g_queueKey) != nullptr; }

    // Huỷ stream trên chính queue của nó, không chờ: không bao giờ huỷ ngay trong callback của stream và
    // không chặn luồng gọi. Entry đã bị xoá trước đó nên sự kiện đến muộn bị Deliver bỏ qua.
    void StopStream(FSEventStreamRef stream) {
        if (!stream) return;
        dispatch_async(queue, ^{
            FSEventStreamStop(stream);
            FSEventStreamInvalidate(stream);
            FSEventStreamRelease(stream);
        });
    }
};

static void StreamCallback(ConstFSEventStreamRef, void* info, size_t count, void* eventPaths,
                           const FSEventStreamEventFlags flags[], const FSEventStreamEventId[]) {
    auto* ci = static_cast<CallbackInfo*>(info);
    char** paths = static_cast<char**>(eventPaths);
    // Lô "thô": name = đường dẫn đầy đủ do FSEvents báo. Deliver (dưới mutex) lọc mục con trực tiếp và cắt
    // thành tên.
    ChangeBatch batch;
    batch.changes.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const FSEventStreamEventFlags f = flags[i];
        FileChange c;
        c.name = paths[i] ? paths[i] : "";
        if (f & kFSEventStreamEventFlagItemCreated) c.kind = ChangeKind::Added;
        else if (f & kFSEventStreamEventFlagItemRemoved) c.kind = ChangeKind::Removed;
        else if (f & kFSEventStreamEventFlagItemRenamed) c.kind = ChangeKind::Renamed;
        else c.kind = ChangeKind::Modified;
        if (f & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped |
                 kFSEventStreamEventFlagKernelDropped))
            batch.overflow = true;
        if (f & kFSEventStreamEventFlagRootChanged) c.oldName = "\x01root";   // thư mục bị xoá / đổi tên / di chuyển
        batch.changes.push_back(std::move(c));
    }
    ci->owner->Deliver(ci->id, batch, false);
}

MacWatcher::MacWatcher() : impl_(std::make_unique<Impl>()) {
    impl_->queue = dispatch_queue_create("ExplorerPlus.Watcher", DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(impl_->queue, &g_queueKey, &g_queueKey, nullptr);
}

MacWatcher::~MacWatcher() {
    std::vector<FSEventStreamRef> streams;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stopping = true;
        for (auto& [id, e] : impl_->entries)
            if (e->stream) streams.push_back(e->stream);
        impl_->entries.clear();
    }
    for (FSEventStreamRef s : streams) {
        FSEventStreamStop(s);
        FSEventStreamInvalidate(s);
        FSEventStreamRelease(s);
    }
    // Chờ mọi block đang xếp hàng trên queue chạy xong trước khi giải phóng CallbackInfo.
    if (!impl_->OnQueue()) dispatch_sync(impl_->queue, ^{});
}

WatchId MacWatcher::Watch(const Path& dir, std::function<void(ChangeBatch)> onChange) {
    auto entry = std::make_unique<Entry>();
    entry->dir = dir;
    entry->onChange = std::move(onChange);

    Path watchDir = dir;
    if (macos::IsComputer(dir)) {
        entry->volumes = true;
        watchDir = Path("/Volumes");
    }

    WatchId id = 0;
    CallbackInfo* info = nullptr;
    {
        std::lock_guard lock(impl_->mutex);
        id = impl_->nextId++;
        entry->id = id;
        impl_->infos.push_back(std::make_unique<CallbackInfo>(CallbackInfo{this, id}));
        info = impl_->infos.back().get();
    }

    if (macos::IsVirtual(dir) && !entry->volumes) {   // thư mục tag: không có sự kiện
        std::lock_guard lock(impl_->mutex);
        impl_->entries.emplace(id, std::move(entry));
        return id;
    }

    std::string canonical;
    const bool opened = CanonicalPath(watchDir, canonical);
    if (opened) {
        canonical = StripTrailingSlash(canonical);
        entry->keys.push_back(macos::PathKeyOf(Path(canonical)));
        entry->keys.push_back(macos::PathKeyOf(Path(StripTrailingSlash(watchDir.Str()))));
        if (canonical.compare(0, kDataVolumePrefix.size(), kDataVolumePrefix) != 0)
            entry->keys.push_back(macos::PathKeyOf(Path(Utf8(kDataVolumePrefix) + (canonical == "/" ? "" : canonical))));

        FSEventStreamContext context{0, info, nullptr, nullptr, nullptr};
        @autoreleasepool {
            NSString* p = [NSString stringWithUTF8String:canonical.c_str()];
            NSArray* paths = p ? @[ p ] : @[];
            entry->stream = FSEventStreamCreate(
                kCFAllocatorDefault, &StreamCallback, &context, (__bridge CFArrayRef)paths, kFSEventStreamEventIdSinceNow,
                0.05,
                kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer | kFSEventStreamCreateFlagWatchRoot);
        }
    }
    // Đăng ký Entry TRƯỚC khi stream chạy, để sự kiện đầu tiên không bị bỏ qua.
    FSEventStreamRef stream = entry->stream;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->entries.emplace(id, std::move(entry));
    }
    bool failed = !stream;
    if (stream) {
        FSEventStreamSetDispatchQueue(stream, impl_->queue);
        if (!FSEventStreamStart(stream)) {
            failed = true;
            std::lock_guard lock(impl_->mutex);
            if (auto it = impl_->entries.find(id); it != impl_->entries.end()) it->second->stream = nullptr;
            FSEventStreamInvalidate(stream);
            FSEventStreamRelease(stream);
        }
    }
    if (failed) {
        // Không theo dõi được (thư mục không tồn tại, không có quyền): báo một lần để Core liệt kê lại.
        dispatch_async(impl_->queue, ^{
            ChangeBatch b;
            b.overflow = true;
            Deliver(id, b, true);
        });
    }
    return id;
}

void MacWatcher::Deliver(WatchId id, const ChangeBatch& raw, bool stop) {
    std::lock_guard callbackLock(impl_->callbackMutex);
    std::function<void(ChangeBatch)> fn;
    ChangeBatch batch;
    std::vector<Utf8> keys;
    bool volumes = false;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stopping) return;
        auto it = impl_->entries.find(id);
        if (it == impl_->entries.end()) return;   // đã Unwatch
        fn = it->second->onChange;
        batch.dir = it->second->dir;
        keys = it->second->keys;
        volumes = it->second->volumes;
    }
    batch.overflow = raw.overflow;
    for (const FileChange& c : raw.changes) {
        if (c.oldName == "\x01root") {
            stop = true;
            continue;
        }
        const std::string full = StripTrailingSlash(c.name);
        const size_t slash = full.find_last_of('/');
        if (slash == std::string::npos) continue;
        const Utf8 parentKey = macos::PathKeyOf(Path(slash == 0 ? std::string("/") : full.substr(0, slash)));
        bool direct = false;
        for (const Utf8& k : keys) direct = direct || k == parentKey;
        if (!direct) continue;   // sự kiện sâu hơn một cấp (FSEvents theo dõi cả cây) hoặc của chính thư mục
        if (volumes) {
            batch.overflow = true;   // ổ được gắn / tháo: liệt kê lại danh sách volume
            continue;
        }
        FileChange out;
        out.name = full.substr(slash + 1);
        out.kind = c.kind;
        if (c.kind == ChangeKind::Renamed) {
            // FSEvents báo tên cũ và tên mới thành hai sự kiện riêng: còn tồn tại = tên mới.
            struct stat st;
            out.kind = lstat(full.c_str(), &st) == 0 ? ChangeKind::Added : ChangeKind::Removed;
        } else if (c.kind == ChangeKind::Added) {
            struct stat st;   // tạo rồi xoá ngay trong cùng một lô
            if (lstat(full.c_str(), &st) != 0) out.kind = ChangeKind::Removed;
        }
        batch.changes.push_back(std::move(out));
    }
    if (stop) batch.overflow = true;
    if (batch.changes.empty() && !batch.overflow) return;

    if (stop) {
        FSEventStreamRef stream = nullptr;
        {
            std::lock_guard lock(impl_->mutex);
            auto it = impl_->entries.find(id);
            if (it != impl_->entries.end()) {
                stream = it->second->stream;
                impl_->entries.erase(it);
            }
        }
        impl_->StopStream(stream);
    }
    if (fn) fn(std::move(batch));
}

void MacWatcher::Unwatch(WatchId id) {
    std::lock_guard callbackLock(impl_->callbackMutex);
    FSEventStreamRef stream = nullptr;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->entries.find(id);
        if (it == impl_->entries.end()) return;
        stream = it->second->stream;
        impl_->entries.erase(it);
    }
    impl_->StopStream(stream);
}
