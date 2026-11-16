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
    return jobs_->Submit(std::move(r));
}

JobId AppController::Remove(std::vector<Path> sources, bool permanent) {
    if (!jobs_ || sources.empty()) return 0;
    JobRequest r;
    r.type = permanent ? JobType::Delete : JobType::Trash;
    r.sources = std::move(sources);
    return jobs_->Submit(std::move(r));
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
            if (r) ExpectSelection(tab, newName, item.Parent().value_or(Path()));
            if (done) done(r);
        });
    });
}

void AppController::ExpectSelection(TabId tab, Utf8 name, Path dir) {
    pending_[tab] = Pending{std::move(name), std::move(dir),
                            std::chrono::steady_clock::now() + options_.pendingSelectionTimeout};
}

std::vector<std::pair<TabId, uint32_t>> AppController::ApplyPendingSelections() {
    std::vector<std::pair<TabId, uint32_t>> selected;
    const auto now = std::chrono::steady_clock::now();
    for (auto it = pending_.begin(); it != pending_.end();) {
        const TabState* tab = tabs_->FindTab(it->first);
        if (!tab || now > it->second.deadline) {
            it = pending_.erase(it);
            continue;
        }
        bool done = false;
        const Pending& want = it->second;
        if (tab->view.snapshot &&
            (want.dir.Empty() || fs_.PathKey(tab->view.snapshot->path) == fs_.PathKey(want.dir))) {
            const DirectorySnapshot& s = *tab->view.snapshot;
            for (size_t i = 0; i < s.entries.size(); ++i) {
                if (s.Name(s.entries[i]) != want.name) continue;
                const uint32_t entry = static_cast<uint32_t>(i);
                Selection sel;
                sel.entries = {entry};
                sel.anchor = entry;
                sel.focus = entry;
                tabs_->SetSelection(tab->id, std::move(sel));
                selected.emplace_back(it->first, entry);
                done = true;
                break;
            }
        }
        it = done ? pending_.erase(it) : std::next(it);
    }
    return selected;
}
