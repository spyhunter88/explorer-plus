#include "VirtualFS.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

#include "ports/IAppHost.h"
#include "ports/IDirectoryWatcher.h"
#include "ports/IFileSystem.h"

// ---------------------------------------------------------------------------
// Sắp xếp / lọc
// ---------------------------------------------------------------------------

namespace {

char AsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool IsDigit(char c) noexcept { return c >= '0' && c <= '9'; }

int Sign(int v) noexcept { return (v > 0) - (v < 0); }

// So sánh tự nhiên, không phân biệt hoa thường (ASCII). Dãy số được so như số nguyên.
int NaturalCompare(std::string_view a, std::string_view b) noexcept {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (IsDigit(a[i]) && IsDigit(b[j])) {
            size_t si = i, sj = j;
            while (si < a.size() && a[si] == '0') ++si;
            while (sj < b.size() && b[sj] == '0') ++sj;
            size_t ei = si, ej = sj;
            while (ei < a.size() && IsDigit(a[ei])) ++ei;
            while (ej < b.size() && IsDigit(b[ej])) ++ej;
            const size_t la = ei - si, lb = ej - sj;
            if (la != lb) return la < lb ? -1 : 1;
            if (const int c = a.substr(si, la).compare(b.substr(sj, lb)); c != 0) return Sign(c);
            i = ei;
            j = ej;
            continue;
        }
        const char ca = AsciiLower(a[i]), cb = AsciiLower(b[j]);
        if (ca != cb) return static_cast<unsigned char>(ca) < static_cast<unsigned char>(cb) ? -1 : 1;
        ++i;
        ++j;
    }
    if (i < a.size()) return 1;
    if (j < b.size()) return -1;
    return 0;
}

bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.size() > haystack.size()) return false;
    const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                                [](char x, char y) { return AsciiLower(x) == AsciiLower(y); });
    return it != haystack.end();
}

std::string_view ExtensionOf(std::string_view name) noexcept {
    const size_t pos = name.rfind('.');
    if (pos == std::string_view::npos || pos == 0) return {};   // ".bashrc" không có phần mở rộng
    return name.substr(pos + 1);
}

int CompareNames(const DirectorySnapshot& s, const FileEntry& a, const FileEntry& b) noexcept {
    const std::string_view ka = s.SortKey(a), kb = s.SortKey(b);
    int c = (!ka.empty() && !kb.empty()) ? Sign(ka.compare(kb)) : NaturalCompare(s.Name(a), s.Name(b));
    if (c == 0) c = Sign(s.Name(a).compare(s.Name(b)));
    return c;
}

template <class T>
int CompareValues(T a, T b) noexcept {
    return (a < b) ? -1 : (b < a) ? 1 : 0;
}

DirectoryView MakeView(SnapshotPtr snapshot, const SortSpec& sort, const FilterSpec& filter) {
    DirectoryView view;
    view.order = BuildOrder(*snapshot, sort, filter);
    view.snapshot = std::move(snapshot);
    view.sort = sort;
    view.filter = filter;
    return view;
}

} // namespace

std::vector<uint32_t> BuildOrder(const DirectorySnapshot& s, const SortSpec& sort,
                                 const FilterSpec& filter) {
    std::vector<uint32_t> order;
    order.reserve(s.entries.size());
    for (size_t i = 0; i < s.entries.size(); ++i) {
        const FileEntry& e = s.entries[i];
        if (!filter.showHidden && e.IsHidden()) continue;
        if (!filter.text.empty() && !ContainsCaseInsensitive(s.Name(e), filter.text)) continue;
        order.push_back(static_cast<uint32_t>(i));
    }

    std::sort(order.begin(), order.end(), [&](uint32_t ia, uint32_t ib) {
        const FileEntry& a = s.entries[ia];
        const FileEntry& b = s.entries[ib];
        if (sort.directoriesFirst && a.IsDirectory() != b.IsDirectory()) return a.IsDirectory();

        int c = 0;
        switch (sort.column) {
        case SortColumn::Name:
            break;
        case SortColumn::Extension:
            c = NaturalCompare(a.IsDirectory() ? std::string_view{} : ExtensionOf(s.Name(a)),
                               b.IsDirectory() ? std::string_view{} : ExtensionOf(s.Name(b)));
            break;
        case SortColumn::Size:
            c = CompareValues(a.size, b.size);
            break;
        case SortColumn::Modified:
            c = CompareValues(a.modifiedTime, b.modifiedTime);
            break;
        }
        if (c == 0) c = CompareNames(s, a, b);
        if (c == 0) return ia < ib;   // thứ tự toàn phần, kết quả ổn định
        return sort.descending ? c > 0 : c < 0;
    });
    return order;
}

// ---------------------------------------------------------------------------
// VirtualFS::Impl
// ---------------------------------------------------------------------------

struct VirtualFS::Impl {
    using Clock = std::chrono::steady_clock;

    struct Subscription {
        Path           dir;
        ChangeCallback onChanged;
        bool           active = true;
        bool           stale = false;   // thư mục đổi trong lúc tạm dừng: liệt kê lại khi bật lại
    };
    // Một lần theo dõi OS + một lần liệt kê lại cho mỗi thư mục, dùng chung cho mọi Subscription
    // của thư mục đó (khoá: IFileSystem::PathKey — "C:/A" và "c:/a" là một thư mục trên Windows).
    struct DirWatch {
        Path                        dir;   // cách viết của Subscription đầu tiên (dùng để liệt kê lại)
        WatchId                     watchId = 0;
        bool                        flushScheduled = false;   // đã hẹn giờ một lần liệt kê lại
        bool                        flushRunning = false;     // đang liệt kê lại (không chạy hai lần cùng lúc)
        bool                        dirtyWhileRunning = false; // có sự kiện trong lúc đang liệt kê lại
        bool                        broken = false;   // lần liệt kê lại gần nhất thất bại (watch OS có thể đã dừng)
        Clock::duration             lastListCost{0};   // thời gian lần liệt kê lại gần nhất (debounce thích ứng)
        CancellationSource          flushCancel;       // huỷ lần liệt kê lại đang chạy khi bỏ theo dõi
        std::vector<SubscriptionId> subs;
    };

    IFileSystem&       fs;
    IDirectoryWatcher& watcher;
    IAppHost&          host;
    VirtualFSOptions   options;

    // Các task gửi về UI thread kiểm tra cờ này trước khi chạy.
    std::shared_ptr<int> alive = std::make_shared<int>(0);

    // Luồng I/O: hàng đợi theo GỐC đường dẫn (ổ đĩa / share). Mỗi gốc chạy tối đa perRootConcurrency việc
    // cùng lúc, nên một ổ mạng chết (lời gọi OS chặn, token huỷ không ngắt được) chỉ chặn chính nó.
    // Luồng được tạo khi cần, tối đa maxIoThreads.
    struct QueuedTask {
        uint64_t              seq;
        std::function<void()> run;
        CancellationToken     cancel;   // bị huỷ khi còn xếp hàng → chạy ngay (task tự trả Cancelled, không I/O)
    };
    struct RootQueue {
        std::deque<QueuedTask>          tasks;
        size_t                          running = 0;
        std::multiset<Clock::time_point> runningSince;   // lúc bắt đầu của từng việc đang chạy (sức khoẻ vùng)
    };
    mutable std::mutex                         poolMutex;
    std::condition_variable                    poolCv;
    std::unordered_map<Utf8, RootQueue>        roots;
    uint64_t                                   nextSeq = 0;
    size_t                                     idleIo = 0;
    bool                                       stopping = false;
    std::vector<std::thread>                   ioThreads;
    // Luồng CPU riêng cho sắp xếp (BuildView): không bao giờ phải chờ sau I/O.
    std::deque<std::function<void()>>          cpuTasks;
    std::thread                                cpuThread;

    // Timer cho debounce watcher
    std::mutex                                timerMutex;
    std::condition_variable                   timerCv;
    std::multimap<Clock::time_point, Utf8>    timers;   // khoá DirWatch
    bool                                      timerStopping = false;
    std::thread                               timerThread;

    // Đăng ký theo dõi
    std::mutex                                       subMutex;
    std::unordered_map<SubscriptionId, Subscription> subs;
    std::unordered_map<Utf8, DirWatch>               watches;
    SubscriptionId                                   nextSubId = 1;

    Impl(IFileSystem& f, IDirectoryWatcher& w, IAppHost& h, VirtualFSOptions o)
        : fs(f), watcher(w), host(h), options(o) {
        options.perRootConcurrency = std::max<size_t>(1, options.perRootConcurrency);
        options.maxIoThreads = std::max<size_t>(1, options.maxIoThreads);
        cpuThread = std::thread([this] { CpuLoop(); });
        timerThread = std::thread([this] { TimerLoop(); });
    }

    ~Impl() { Shutdown(); }

    void Shutdown() {
        // 1. Ngừng nhận sự kiện watcher. Unwatch đảm bảo callback không còn chạy sau khi trả về.
        std::vector<WatchId> watchIds;
        {
            std::lock_guard lock(subMutex);
            for (auto& [key, w] : watches) {
                w.flushCancel.Cancel();
                if (w.watchId != 0) watchIds.push_back(w.watchId);
            }
            watches.clear();
            subs.clear();
        }
        for (WatchId w : watchIds) watcher.Unwatch(w);

        // 2. Dừng timer.
        {
            std::lock_guard lock(timerMutex);
            timerStopping = true;
        }
        timerCv.notify_all();
        if (timerThread.joinable()) timerThread.join();

        // 3. Dừng worker; task chưa chạy bị bỏ.
        {
            std::lock_guard lock(poolMutex);
            stopping = true;
            roots.clear();
            cpuTasks.clear();
        }
        poolCv.notify_all();
        for (auto& t : ioThreads)
            if (t.joinable()) t.join();
        if (cpuThread.joinable()) cpuThread.join();
    }

    // Vùng I/O (IFileSystem::IoDomain): "C:/", "//srv/share/", "cloud:..."; "" cho đường dẫn ảo như This PC.
    // PathKey là idempotent, nên vùng của một khoá DirWatch tính lại được từ chính khoá đó.
    Utf8 DomainOfKey(const Utf8& key) const { return fs.IoDomain(Path(key)); }
    Utf8 RootKey(const Path& p) const { return fs.IoDomain(p); }

    void EnqueueIo(const Utf8& root, std::function<void()> task, CancellationToken cancel = {}) {
        {
            std::lock_guard lock(poolMutex);
            if (stopping) return;
            roots[root].tasks.push_back(QueuedTask{nextSeq++, std::move(task), std::move(cancel)});
            // Không còn luồng rảnh: tạo thêm, kể cả khi các luồng hiện có đang kẹt ở vùng khác.
            if (idleIo == 0 && ioThreads.size() < options.maxIoThreads)
                ioThreads.emplace_back([this] { IoLoop(); });
        }
        poolCv.notify_all();
    }

    // Gọi khi giữ poolMutex.
    IoDomainStatus StatusLocked(const Utf8& domain, Clock::time_point now) const {
        IoDomainStatus s;
        const auto it = roots.find(domain);
        if (it == roots.end()) return s;
        const RootQueue& q = it->second;
        s.running = q.runningSince.size();
        s.queued = q.tasks.size();
        if (q.runningSince.empty()) return s;
        s.longestRunning = std::chrono::duration_cast<std::chrono::milliseconds>(now - *q.runningSince.begin());
        if (s.longestRunning >= options.slowAfter) s.health = IoDomainHealth::Slow;
        // Mọi chỗ của vùng đều bị chiếm bởi việc chạy quá lâu (kể cả việc mới nhất): việc mới sẽ không tới lượt.
        if (s.running >= options.perRootConcurrency && now - *q.runningSince.rbegin() >= options.unresponsiveAfter)
            s.health = IoDomainHealth::Unresponsive;
        return s;
    }

    IoDomainStatus Status(const Utf8& domain) const {
        std::lock_guard lock(poolMutex);
        return StatusLocked(domain, Clock::now());
    }

    void EnqueueCpu(std::function<void()> task) {
        {
            std::lock_guard lock(poolMutex);
            if (stopping) return;
            cpuTasks.push_back(std::move(task));
        }
        poolCv.notify_all();
    }

    // Việc đến sớm nhất trong các gốc còn chỗ (running < perRootConcurrency). Gọi khi giữ poolMutex.
    // Việc đã bị huỷ được lấy trước, bất kể gốc còn chỗ hay không (bypass = true): nó trả Cancelled ngay mà không
    // gọi OS, nên callback của tab đã rời đi không phải chờ sau các việc đang kẹt của vùng.
    bool TakeIo(Utf8& root, std::function<void()>& run, bool& bypass) {
        for (auto& [key, q] : roots) {
            for (auto t = q.tasks.begin(); t != q.tasks.end(); ++t) {
                if (!t->cancel.IsCancelled()) continue;
                root = key;
                run = std::move(t->run);
                q.tasks.erase(t);
                bypass = true;
                return true;
            }
        }
        bypass = false;
        RootQueue* best = nullptr;
        const Utf8* bestKey = nullptr;
        for (auto& [key, q] : roots) {
            if (q.tasks.empty() || q.running >= options.perRootConcurrency) continue;
            if (!best || q.tasks.front().seq < best->tasks.front().seq) {
                best = &q;
                bestKey = &key;
            }
        }
        if (!best) return false;
        root = *bestKey;
        run = std::move(best->tasks.front().run);
        best->tasks.pop_front();
        ++best->running;
        return true;
    }

    static void RunGuarded(const std::function<void()>& task) {
        try {
            task();
        } catch (...) {
            // Không để exception giết worker. Lỗi nghiệp vụ đã được đổi sang Result trong task.
        }
    }

    void IoLoop() {
        std::unique_lock lock(poolMutex);
        for (;;) {
            if (stopping) return;
            Utf8 root;
            std::function<void()> run;
            bool bypass = false;
            if (!TakeIo(root, run, bypass)) {
                ++idleIo;
                poolCv.wait(lock);
                --idleIo;
                continue;
            }
            const auto started = Clock::now();
            if (!bypass) roots[root].runningSince.insert(started);
            lock.unlock();
            RunGuarded(run);
            run = nullptr;   // huỷ capture ngoài khoá
            lock.lock();
            if (auto it = roots.find(root); it != roots.end()) {
                RootQueue& q = it->second;
                if (!bypass) {
                    --q.running;
                    if (auto s = q.runningSince.find(started); s != q.runningSince.end()) q.runningSince.erase(s);
                }
                if (q.running == 0 && q.tasks.empty()) roots.erase(it);
            }
            poolCv.notify_all();   // gốc này vừa có chỗ
        }
    }

    void CpuLoop() {
        std::unique_lock lock(poolMutex);
        for (;;) {
            poolCv.wait(lock, [this] { return stopping || !cpuTasks.empty(); });
            if (stopping) return;
            auto task = std::move(cpuTasks.front());
            cpuTasks.pop_front();
            lock.unlock();
            RunGuarded(task);
            task = nullptr;
            lock.lock();
        }
    }

    void TimerLoop() {
        std::unique_lock lock(timerMutex);
        for (;;) {
            if (timerStopping) return;
            if (timers.empty()) {
                timerCv.wait(lock);
                continue;
            }
            const auto due = timers.begin()->first;
            if (Clock::now() < due) {
                timerCv.wait_until(lock, due);
                continue;
            }
            Utf8 key = std::move(timers.begin()->second);
            timers.erase(timers.begin());
            lock.unlock();
            const Utf8 root = DomainOfKey(key);
            EnqueueIo(root, [this, key = std::move(key)] { Flush(key); });
            lock.lock();
        }
    }

    // Gửi việc về UI thread; bỏ qua nếu VirtualFS đã bị huỷ.
    void Post(std::function<void()> fn) {
        std::weak_ptr<int> weak = alive;
        host.PostToUI([weak, fn = std::move(fn)] {
            if (!weak.expired()) fn();
        });
    }

    Result<DirectoryView> LoadNow(const Path& dir, uint64_t generation, const SortSpec& sort,
                                  const FilterSpec& filter, const CancellationToken& cancel) {
        if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dir);
        try {
            auto listed = fs.Enumerate(dir, cancel);
            if (!listed) return MakeUnexpected(listed.Error());
            if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dir);

            auto snapshot = std::make_shared<DirectorySnapshot>(std::move(listed).Value());
            snapshot->generation = generation;
            return MakeView(std::move(snapshot), sort, filter);
        } catch (const std::exception& e) {
            return MakeUnexpected(FsError{FsErrorCode::Unknown, dir, 0, e.what()});
        }
    }

    // Watcher thread (hoặc bất kỳ luồng nào). Chỉ liệt kê lại khi còn ít nhất một Subscription đang bật;
    // các Subscription tạm dừng chỉ được đánh dấu "cũ".
    void OnChange(const Utf8& key) {
        Clock::duration delay = options.debounce;
        {
            std::lock_guard lock(subMutex);
            auto it = watches.find(key);
            if (it == watches.end()) return;
            bool anyActive = false;
            for (SubscriptionId id : it->second.subs) {
                auto s = subs.find(id);
                if (s == subs.end()) continue;
                if (s->second.active) anyActive = true;
                else s->second.stale = true;
            }
            if (!anyActive || it->second.flushScheduled) return;
            if (it->second.flushRunning) {   // gộp vào một lần liệt kê lại ngay sau lần đang chạy
                it->second.dirtyWhileRunning = true;
                return;
            }
            it->second.flushScheduled = true;
            delay = FlushDelayLocked(it->second);
        }
        ScheduleFlush(key, delay);
    }

    // Thư mục liệt kê lâu (lớn, ổ mạng) mà đổi liên tục (tải xuống, giải nén): giãn nhịp liệt kê lại theo chi phí
    // lần trước, để phần lớn thời gian không bị dành cho việc liệt kê lại. Gọi khi giữ subMutex.
    Clock::duration FlushDelayLocked(const DirWatch& w) const {
        const Clock::duration ceiling = std::max<Clock::duration>(options.debounce, options.maxDebounce);
        return std::clamp<Clock::duration>(w.lastListCost * 4, options.debounce, ceiling);
    }

    void ScheduleFlush(const Utf8& key, Clock::duration delay) {
        {
            std::lock_guard lock(timerMutex);
            timers.emplace(Clock::now() + delay, key);
        }
        timerCv.notify_all();
    }

    // Worker thread. Liệt kê lại toàn bộ thay vì vá snapshot: sortKey và iconClass chỉ
    // platform tính được trong Enumerate (docs/ARCHITECTURE.md §8.2). Một lần cho mọi Subscription
    // của thư mục; kết quả được phát tới các Subscription đang bật.
    void Flush(const Utf8& key) {
        Path dir;
        CancellationToken cancel;
        {
            std::lock_guard lock(subMutex);
            auto it = watches.find(key);
            if (it == watches.end()) return;
            if (it->second.flushRunning) return;   // lần đang chạy sẽ tự hẹn lần tiếp theo (dirtyWhileRunning)
            it->second.flushScheduled = false;   // sự kiện đến sau điểm này: dirtyWhileRunning
            it->second.flushRunning = true;
            dir = it->second.dir;
            cancel = it->second.flushCancel.Token();
        }

        const auto started = Clock::now();
        auto listed = fs.Enumerate(dir, cancel);
        bool again = false;
        Clock::duration delay{};
        {
            std::lock_guard lock(subMutex);
            if (auto it = watches.find(key); it != watches.end()) {
                DirWatch& w = it->second;
                w.flushRunning = false;
                w.lastListCost = Clock::now() - started;
                if (w.dirtyWhileRunning && !cancel.IsCancelled()) {
                    w.dirtyWhileRunning = false;
                    w.flushScheduled = true;
                    delay = FlushDelayLocked(w);
                    again = true;
                }
            }
        }
        if (again) ScheduleFlush(key, delay);
        if (cancel.IsCancelled()) return;   // đã bỏ theo dõi: không phát, không đánh dấu hỏng
        Result<SnapshotPtr> result = listed
            ? Result<SnapshotPtr>(SnapshotPtr(std::make_shared<DirectorySnapshot>(std::move(listed).Value())))
            : Result<SnapshotPtr>(MakeUnexpected(listed.Error()));   // ví dụ: thư mục bị xoá

        Post([this, key, result = std::move(result)] {
            std::vector<SubscriptionId> targets;
            {
                std::lock_guard lock(subMutex);
                auto it = watches.find(key);
                if (it == watches.end()) return;   // mọi Subscription đã huỷ
                if (!result) it->second.broken = true;
                targets = it->second.subs;
            }
            // Gọi từng callback ngoài khoá; kiểm tra lại trước mỗi lần vì callback trước có thể
            // Unsubscribe / tạm dừng các Subscription sau.
            for (SubscriptionId id : targets) {
                ChangeCallback cb;
                {
                    std::lock_guard lock(subMutex);
                    auto s = subs.find(id);
                    if (s == subs.end()) continue;
                    if (!s->second.active) {
                        s->second.stale = true;
                        continue;
                    }
                    s->second.stale = false;
                    cb = s->second.onChanged;
                }
                cb(result);
            }
        });
    }
};

// ---------------------------------------------------------------------------
// VirtualFS
// ---------------------------------------------------------------------------

VirtualFS::VirtualFS(IFileSystem& fs, IDirectoryWatcher& watcher, IAppHost& host,
                     VirtualFSOptions options)
    : impl_(std::make_unique<Impl>(fs, watcher, host, options)) {}

VirtualFS::~VirtualFS() = default;

void VirtualFS::Load(const Path& dir, uint64_t generation, const SortSpec& sort,
                     const FilterSpec& filter, CancellationToken cancel, ViewCallback onReady) {
    Impl* impl = impl_.get();
    const Utf8 domain = impl->RootKey(dir);
    if (impl->Status(domain).health == IoDomainHealth::Unresponsive) {
        // Xếp hàng sau các việc đang kẹt thì không biết bao giờ tới lượt: báo lỗi ngay để người dùng thử lại sau.
        FsError error{FsErrorCode::NetworkUnavailable, dir, 0, "The location isn't responding."};
        impl->Post([cb = std::move(onReady), generation, error = std::move(error)]() mutable {
            cb(generation, Result<DirectoryView>(Unexpected<FsError>{std::move(error)}));
        });
        return;
    }
    CancellationToken queued = cancel;
    impl->EnqueueIo(domain, [impl, dir, generation, sort, filter, cancel = std::move(cancel),
                   cb = std::move(onReady)] {
        auto result = impl->LoadNow(dir, generation, sort, filter, cancel);
        impl->Post([cb, generation, result = std::move(result)]() mutable {
            cb(generation, std::move(result));
        });
    }, std::move(queued));
}

IoDomainStatus VirtualFS::DomainStatus(const Path& path) const {
    return impl_->Status(impl_->RootKey(path));
}

void VirtualFS::BuildView(SnapshotPtr snapshot, uint64_t generation, const SortSpec& sort,
                          const FilterSpec& filter, CancellationToken cancel, ViewCallback onReady) {
    Impl* impl = impl_.get();
    impl->EnqueueCpu([impl, snapshot = std::move(snapshot), generation, sort, filter,
                   cancel = std::move(cancel), cb = std::move(onReady)] {
        Result<DirectoryView> result = cancel.IsCancelled()
            ? Result<DirectoryView>(MakeFsError(FsErrorCode::Cancelled, snapshot->path))
            : Result<DirectoryView>(MakeView(snapshot, sort, filter));
        impl->Post([cb, generation, result = std::move(result)]() mutable {
            cb(generation, std::move(result));
        });
    });
}

VirtualFS::SubscriptionId VirtualFS::Subscribe(const Path& dir, ChangeCallback onChanged, bool active) {
    Impl* impl = impl_.get();
    const Utf8 key = impl->fs.PathKey(dir);
    SubscriptionId id;
    bool needWatch = false;
    WatchId oldWatch = 0;
    {
        std::lock_guard lock(impl->subMutex);
        id = impl->nextSubId++;
        impl->subs.emplace(id, Impl::Subscription{dir, std::move(onChanged), active, false});
        Impl::DirWatch& w = impl->watches[key];
        if (w.subs.empty()) w.dir = dir;
        w.subs.push_back(id);
        // Thư mục mới, hoặc lần liệt kê lại trước đó thất bại (watch OS có thể đã ngừng): theo dõi lại.
        needWatch = w.subs.size() == 1 || w.broken;
        if (w.broken) {
            oldWatch = w.watchId;
            w.watchId = 0;
            w.broken = false;
        }
    }
    // Không giữ khoá khi gọi watcher: callback của nó (OnChange) cần subMutex.
    if (oldWatch != 0) impl->watcher.Unwatch(oldWatch);
    if (needWatch) {
        const WatchId watchId = impl->watcher.Watch(dir, [impl, key](ChangeBatch) { impl->OnChange(key); });
        bool orphan = false;
        {
            std::lock_guard lock(impl->subMutex);
            if (auto it = impl->watches.find(key); it != impl->watches.end()) it->second.watchId = watchId;
            else orphan = true;
        }
        if (orphan && watchId != 0) impl->watcher.Unwatch(watchId);
    }
    return id;
}

void VirtualFS::Unsubscribe(SubscriptionId id) {
    Impl* impl = impl_.get();
    WatchId watchId = 0;
    {
        std::lock_guard lock(impl->subMutex);
        auto it = impl->subs.find(id);
        if (it == impl->subs.end()) return;
        const Utf8 key = impl->fs.PathKey(it->second.dir);
        impl->subs.erase(it);
        if (auto w = impl->watches.find(key); w != impl->watches.end()) {
            auto& ids = w->second.subs;
            ids.erase(std::remove(ids.begin(), ids.end(), id), ids.end());
            if (ids.empty()) {   // Subscription cuối của thư mục: bỏ theo dõi OS, huỷ lần liệt kê lại đang chạy
                w->second.flushCancel.Cancel();
                watchId = w->second.watchId;
                impl->watches.erase(w);
            }
        }
    }
    // Không giữ khoá khi Unwatch: watcher có thể đang gọi OnChange (cần subMutex).
    if (watchId != 0) impl->watcher.Unwatch(watchId);
}

void VirtualFS::SetSubscriptionActive(SubscriptionId id, bool active) {
    Impl* impl = impl_.get();
    Utf8 flushKey;
    {
        std::lock_guard lock(impl->subMutex);
        auto it = impl->subs.find(id);
        if (it == impl->subs.end() || it->second.active == active) return;
        it->second.active = active;
        if (!active || !it->second.stale) return;
        // Bật lại sau khi thư mục đã đổi: liệt kê lại ngay (không chờ debounce).
        auto w = impl->watches.find(impl->fs.PathKey(it->second.dir));
        if (w == impl->watches.end() || w->second.flushScheduled) return;
        if (w->second.flushRunning) {   // lần đang chạy sẽ hẹn thêm một lần ngay sau nó
            w->second.dirtyWhileRunning = true;
            return;
        }
        w->second.flushScheduled = true;
        flushKey = w->first;
    }
    const Utf8 root = impl->DomainOfKey(flushKey);
    impl->EnqueueIo(root, [impl, key = std::move(flushKey)] { impl->Flush(key); });
}

void VirtualFS::ProbeDirectory(const Path& dir, std::function<void(bool exists)> onResult) {
    Impl* impl = impl_.get();
    impl->EnqueueIo(impl->RootKey(dir), [impl, dir, cb = std::move(onResult)] {
        auto st = impl->fs.Stat(dir);
        const bool exists = st && (st->flags & EntryFlag_Directory) != 0;
        impl->Post([cb, exists] { cb(exists); });
    });
}
