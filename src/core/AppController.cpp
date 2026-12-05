#include "AppController.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "ports/IAppHost.h"
#include "ports/IFileSystem.h"

// Một luồng tuần tự cho việc lẻ có thể chặn (tạo thư mục, đổi tên). Huỷ: bỏ việc chưa chạy, chờ việc đang chạy.
class AppController::Worker {
public:
    Worker() : thread_([this] { Loop(); }) {}
    ~Worker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            tasks_.clear();
        }
        cv_.notify_all();
        thread_.join();
    }
    void Post(std::function<void()> task) {
        {
            std::lock_guard lock(mutex_);
            if (stop_) return;
            tasks_.push_back(std::move(task));
        }
        cv_.notify_one();
    }

private:
    void Loop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this] { return stop_ || !tasks_.empty(); });
                if (stop_) return;
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            try {
                task();
            } catch (...) {
                // lỗi nghiệp vụ đã là Result; không để exception giết luồng
            }
        }
    }

    std::mutex                        mutex_;
    std::condition_variable           cv_;
    std::deque<std::function<void()>> tasks_;
    bool                              stop_ = false;
    std::thread                       thread_;
};

AppController::AppController(IFileSystem& fs, IDirectoryWatcher& watcher, IAppHost& host, ILaneLock* laneLock,
                             AppControllerOptions options)
    : fs_(fs), host_(host), options_(options) {
    vfs_ = std::make_unique<VirtualFS>(fs, watcher, host, options_.vfs);
    tabs_ = std::make_unique<TabManager>(*vfs_, host, options_.tabs);
    jobs_ = std::make_unique<JobQueue>(fs, host, laneLock);
    // JobQueue chặn callback sau khi chính nó bị huỷ, và nó luôn bị huỷ trước AppController.
    jobs_->SetFinishedHandler([this](const JobResult& r) { OnJobFinished(r); });
    worker_ = std::make_unique<Worker>();
}

AppController::~AppController() {
    worker_.reset();
    jobs_.reset();
    tabs_.reset();
    vfs_.reset();
}

void AppController::StopJobs() { jobs_.reset(); }

JobId AppController::CopyOrMove(std::vector<Path> sources, const Path& targetDir, bool move) {
    if (!jobs_ || sources.empty() || targetDir.Empty()) return 0;
    if (move) {
        const Utf8 target = fs_.PathKey(targetDir);
        const bool allThere = std::all_of(sources.begin(), sources.end(), [&](const Path& p) {
            const auto parent = p.Parent();
            return parent && fs_.PathKey(*parent) == target;
        });
        if (allThere) return 0;
    }
    JobRequest r;
    r.type = move ? JobType::Move : JobType::Copy;
    r.sources = std::move(sources);
    r.targetDir = targetDir;
    const JobId id = jobs_->Submit(std::move(r));
    if (move) recording_[id] = UndoKind::Move;
    return id;
}

JobId AppController::Remove(std::vector<Path> sources, bool permanent) {
    if (!jobs_ || sources.empty()) return 0;
    JobRequest r;
    r.type = permanent ? JobType::Delete : JobType::Trash;
    r.sources = std::move(sources);
    const JobId id = jobs_->Submit(std::move(r));
    if (!permanent) recording_[id] = UndoKind::Trash;
    return id;
}

bool AppController::Undo(TabId tab) {
    auto entry = history_.Pop();
    if (!entry || !jobs_) return false;
    undoQueue_.push_back(QueuedUndo{tab, std::move(*entry)});
    StartNextUndo();
    return true;
}

void AppController::StartNextUndo() {
    if (!jobs_ || undoJob_ != 0 || undoQueue_.empty()) return;
    QueuedUndo next = std::move(undoQueue_.front());
    undoQueue_.pop_front();
    JobRequest r;
    switch (next.entry.kind) {
    case UndoKind::Move: r.type = JobType::Move; break;
    case UndoKind::Rename: r.type = JobType::Rename; break;
    case UndoKind::Trash: r.type = JobType::Restore; break;
    }
    for (const JobItemDone& item : next.entry.items) {   // ngược lại: từ chỗ hiện tại về chỗ cũ
        r.sources.push_back(item.to);
        r.targets.push_back(item.from);
    }
    const JobRequest submitted = r;
    undoJob_ = jobs_->Submit(std::move(r));
    undoTab_ = next.tab;
    if (undoSubmitted_) undoSubmitted_(undoJob_, submitted);
}

void AppController::OnJobFinished(const JobResult& result) {
    if (result.id == undoJob_) {
        undoJob_ = 0;
        // Chọn các mục vừa trả về (cùng thư mục với mục đầu tiên).
        if (!result.items.empty()) {
            const Path dir = result.items.front().to.Parent().value_or(Path());
            std::vector<Utf8> names;
            for (const JobItemDone& item : result.items)
                if (item.to.Parent().value_or(Path()) == dir) names.emplace_back(item.to.FileName());
            ExpectSelection(undoTab_, std::move(names), dir);
            host_.RequestRender();
        }
        StartNextUndo();
        return;
    }
    auto it = recording_.find(result.id);
    if (it == recording_.end()) return;
    const UndoKind kind = it->second;
    recording_.erase(it);
    history_.Push(UndoEntry{kind, result.items});
}

void AppController::CreateFolder(TabId tab, const Path& dir, Utf8 name, Done done) {
    std::weak_ptr<int> weak = alive_;
    worker_->Post([this, weak, tab, dir, name = std::move(name), done = std::move(done)] {
        Result<void> r = fs_.MakeDirectory(dir.Join(name));
        host_.PostToUI([this, weak, tab, dir, name, r = std::move(r), done] {
            if (weak.expired()) return;
            if (r) ExpectSelection(tab, name, dir);
            if (done) done(r);
        });
    });
}

void AppController::Rename(TabId tab, const Path& item, Utf8 newName, Done done) {
    std::weak_ptr<int> weak = alive_;
    worker_->Post([this, weak, tab, item, newName = std::move(newName), done = std::move(done)] {
        Result<void> r = fs_.Rename(item, newName);
        host_.PostToUI([this, weak, tab, item, newName, r = std::move(r), done] {
            if (weak.expired()) return;
            if (r) {
                const Path parent = item.Parent().value_or(Path());
                ExpectSelection(tab, newName, parent);
                history_.Push(UndoEntry{UndoKind::Rename, {JobItemDone{item, parent.Join(newName)}}});
            }
            if (done) done(r);
        });
    });
}

void AppController::ExpectSelection(TabId tab, Utf8 name, Path dir) {
    std::vector<Utf8> names;
    names.push_back(std::move(name));
    ExpectSelection(tab, std::move(names), std::move(dir));
}

void AppController::ExpectSelection(TabId tab, std::vector<Utf8> names, Path dir) {
    if (names.empty()) return;
    pending_[tab] = Pending{std::move(names), std::move(dir),
                            std::chrono::steady_clock::now() + options_.pendingSelectionTimeout};
}

std::vector<std::pair<TabId, uint32_t>> AppController::ApplyPendingSelections() {
    std::vector<std::pair<TabId, uint32_t>> selected;
    const auto now = std::chrono::steady_clock::now();
    for (auto it = pending_.begin(); it != pending_.end();) {
        const TabState* tab = tabs_->FindTab(it->first);
        const bool expired = now > it->second.deadline;
        if (!tab) {
            it = pending_.erase(it);
            continue;
        }
        bool done = expired;
        const Pending& want = it->second;
        if (tab->view.snapshot &&
            (want.dir.Empty() || fs_.PathKey(tab->view.snapshot->path) == fs_.PathKey(want.dir))) {
            const DirectorySnapshot& s = *tab->view.snapshot;
            std::map<std::string_view, uint32_t> byName;   // tên đang chờ → entry
            for (const Utf8& n : want.names) byName.emplace(n, UINT32_MAX);
            size_t found = 0;
            for (size_t i = 0; i < s.entries.size() && found < byName.size(); ++i) {
                auto hit = byName.find(s.Name(s.entries[i]));
                if (hit == byName.end() || hit->second != UINT32_MAX) continue;
                hit->second = static_cast<uint32_t>(i);
                ++found;
            }
            // Đủ hết; hoặc hết hạn mà đã có một phần.
            if (found > 0 && (found == byName.size() || expired)) {
                Selection sel;
                for (const auto& [name, entry] : byName)
                    if (entry != UINT32_MAX) sel.entries.push_back(entry);
                std::sort(sel.entries.begin(), sel.entries.end());
                uint32_t focus = byName[want.names.front()];
                if (focus == UINT32_MAX) focus = sel.entries.front();
                sel.anchor = focus;
                sel.focus = focus;
                tabs_->SetSelection(tab->id, std::move(sel));
                selected.emplace_back(it->first, focus);
                done = true;
            }
        }
        it = done ? pending_.erase(it) : std::next(it);
    }
    return selected;
}
