#include "JobQueue.h"

#include <algorithm>
#include <exception>

#include "ports/IAppHost.h"
#include "ports/IFileSystem.h"

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------------------
// Cấu trúc nội bộ
// ---------------------------------------------------------------------------

struct JobQueue::Job final : IProgressSink {
    JobQueue*          owner = nullptr;
    JobId              id = 0;
    JobRequest         request;
    CancellationSource cancel;

    // --- Bảo vệ bởi owner->mutex_ ---
    JobState               state = JobState::Queued;
    bool                   pauseRequested = false;
    bool                   started = false;
    bool                   routed = false;
    bool                   runNow = false;
    Utf8                   laneKey;
    Utf8                   currentFile;
    std::optional<FsError> lastError;
    std::deque<std::pair<Clock::time_point, uint64_t>> speedSamples;

    // --- Chỉ worker đang chạy job truy cập ---
    std::optional<ConflictDecision> nameConflictPolicy;   // "áp dụng cho tất cả" với AlreadyExists
    std::optional<ConflictDecision> errorPolicy;          // "áp dụng cho tất cả" với lỗi khác
    uint64_t                        completedBytes = 0;   // tổng byte của các file đã xử lý xong

    // --- Đọc từ mọi luồng ---
    std::atomic<uint64_t> bytesDone{0}, bytesTotal{0};
    std::atomic<uint64_t> filesDone{0}, filesTotal{0}, filesSkipped{0}, filesFailed{0};

    void OnProgress(uint64_t done, uint64_t) override { owner->OnFileProgress(*this, done); }
};

struct JobQueue::Lane {
    std::deque<JobId> queue;
    std::thread       thread;
};

struct JobQueue::WorkItem {
    Path     source;
    Path     target;
    bool     isDirectory = false;
    uint64_t size = 0;
    size_t   top = 0;   // chỉ số trong request.sources
};

namespace {

bool IsUnder(const Path& child, const Path& parent) {
    const Utf8& c = child.Str();
    const Utf8& p = parent.Str();
    if (c.size() <= p.size() || c.compare(0, p.size(), p) != 0) return false;
    return p.back() == '/' || c[p.size()] == '/';
}

} // namespace

// ---------------------------------------------------------------------------
// Vòng đời
// ---------------------------------------------------------------------------

JobQueue::JobQueue(IFileSystem& fs, IAppHost& host) : fs_(fs), host_(host) {
    routerThread_ = std::thread([this] { RouterLoop(); });
}

JobQueue::~JobQueue() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& [id, job] : jobs_) job->cancel.Cancel();
    }
    wakeCv_.notify_all();
    if (routerThread_.joinable()) routerThread_.join();
    for (auto& [key, lane] : lanes_)
        if (lane->thread.joinable()) lane->thread.join();
    for (auto& t : detached_)
        if (t.joinable()) t.join();
}

// ---------------------------------------------------------------------------
// API công khai
// ---------------------------------------------------------------------------

void JobQueue::SetConflictHandler(ConflictHandler handler) {
    std::lock_guard lock(mutex_);
    conflictHandler_ = std::move(handler);
}

JobId JobQueue::Submit(JobRequest request) {
    JobId id;
    {
        std::lock_guard lock(mutex_);
        id = nextId_++;
        auto job = std::make_unique<Job>();
        job->owner = this;
        job->id = id;
        job->request = std::move(request);
        jobs_.emplace(id, std::move(job));
        routerQueue_.push_back(id);
    }
    wakeCv_.notify_all();
    host_.RequestRender();
    return id;
}

void JobQueue::Pause(JobId id) {
    {
        std::lock_guard lock(mutex_);
        auto it = jobs_.find(id);
        if (it == jobs_.end() || IsFinished(it->second->state)) return;
        Job& job = *it->second;
        job.pauseRequested = true;
        if (!job.started) job.state = JobState::Paused;
    }
    host_.RequestRender();
}

void JobQueue::Resume(JobId id) {
    {
        std::lock_guard lock(mutex_);
        auto it = jobs_.find(id);
        if (it == jobs_.end() || IsFinished(it->second->state)) return;
        Job& job = *it->second;
        job.pauseRequested = false;
        if (!job.started && job.state == JobState::Paused) job.state = JobState::Queued;
    }
    wakeCv_.notify_all();
    host_.RequestRender();
}

void JobQueue::Cancel(JobId id) {
    {
        std::lock_guard lock(mutex_);
        auto it = jobs_.find(id);
        if (it == jobs_.end() || IsFinished(it->second->state)) return;
        Job& job = *it->second;
        job.cancel.Cancel();
        if (!job.started) job.state = JobState::Cancelled;   // worker sẽ bỏ qua
    }
    wakeCv_.notify_all();
    host_.RequestRender();
}

void JobQueue::CancelAll() {
    std::vector<JobId> ids;
    {
        std::lock_guard lock(mutex_);
        for (auto& [id, job] : jobs_) ids.push_back(id);
    }
    for (JobId id : ids) Cancel(id);
}

void JobQueue::RunNow(JobId id) {
    {
        std::lock_guard lock(mutex_);
        auto it = jobs_.find(id);
        if (it == jobs_.end()) return;
        Job& job = *it->second;
        if (job.started || IsFinished(job.state)) return;
        job.runNow = true;
        job.pauseRequested = false;
        job.state = JobState::Queued;
        if (!job.routed) return;   // router sẽ khởi chạy khi xác định xong lane

        if (auto lane = lanes_.find(job.laneKey); lane != lanes_.end()) {
            auto& q = lane->second->queue;
            q.erase(std::remove(q.begin(), q.end(), id), q.end());
        }
        StartDetached(job);
    }
    host_.RequestRender();
}

void JobQueue::ClearFinished() {
    {
        std::lock_guard lock(mutex_);
        for (auto it = jobs_.begin(); it != jobs_.end();) {
            if (IsFinished(it->second->state)) it = jobs_.erase(it);
            else ++it;
        }
    }
    host_.RequestRender();
}

std::vector<JobProgress> JobQueue::Snapshot() const {
    std::lock_guard lock(mutex_);
    std::vector<JobProgress> out;
    out.reserve(jobs_.size());
    for (const auto& [id, job] : jobs_) {
        JobProgress p;
        p.id = id;
        p.type = job->request.type;
        p.state = job->state;
        p.bytesDone = job->bytesDone;
        p.bytesTotal = job->bytesTotal;
        p.filesDone = job->filesDone;
        p.filesTotal = job->filesTotal;
        p.filesSkipped = job->filesSkipped;
        p.filesFailed = job->filesFailed;
        p.currentFile = job->currentFile;
        p.lastError = job->lastError;
        const auto& s = job->speedSamples;
        if (s.size() >= 2 && job->state == JobState::Running) {
            const double seconds = std::chrono::duration<double>(s.back().first - s.front().first).count();
            if (seconds > 0) p.bytesPerSecond = static_cast<double>(s.back().second - s.front().second) / seconds;
        }
        out.push_back(std::move(p));
    }
    return out;
}

bool JobQueue::HasActiveJobs() const {
    std::lock_guard lock(mutex_);
    return std::any_of(jobs_.begin(), jobs_.end(),
                       [](const auto& kv) { return !IsFinished(kv.second->state); });
}

// ---------------------------------------------------------------------------
// Router và lane
// ---------------------------------------------------------------------------

Utf8 JobQueue::ResolveLaneKey(const JobRequest& request) {
    const bool writesToTarget = request.type == JobType::Copy || request.type == JobType::Move;
    Path where = writesToTarget ? request.targetDir
                                : (request.sources.empty() ? Path() : request.sources.front());
    if (where.Empty()) return "?";
    auto volume = fs_.GetVolume(where);
    if (!volume || volume->physicalId.empty()) return "?";
    return volume->physicalId;
}

void JobQueue::RouterLoop() {
    for (;;) {
        JobId id;
        JobRequest request;
        {
            std::unique_lock lock(mutex_);
            wakeCv_.wait(lock, [this] { return stopping_ || !routerQueue_.empty(); });
            if (stopping_) return;
            id = routerQueue_.front();
            routerQueue_.pop_front();
            auto it = jobs_.find(id);
            if (it == jobs_.end() || IsFinished(it->second->state)) continue;
            request = it->second->request;
        }

        const Utf8 key = ResolveLaneKey(request);   // I/O — không giữ khoá

        {
            std::lock_guard lock(mutex_);
            auto it = jobs_.find(id);
            if (it == jobs_.end()) continue;
            Job& job = *it->second;
            job.laneKey = key;
            job.routed = true;
            if (IsFinished(job.state)) continue;
            if (job.runNow) {
                StartDetached(job);
                continue;
            }
            auto& lane = lanes_[key];
            if (!lane) {
                lane = std::make_unique<Lane>();
                Lane* raw = lane.get();
                raw->thread = std::thread([this, raw] { LaneLoop(*raw); });
            }
            lane->queue.push_back(id);
        }
        wakeCv_.notify_all();
    }
}

void JobQueue::StartDetached(Job& job) {
    job.started = true;
    Job* raw = &job;
    detached_.emplace_back([this, raw] { RunJob(*raw); });
}

std::optional<JobId> JobQueue::TakeRunnable(Lane& lane) {
    for (auto it = lane.queue.begin(); it != lane.queue.end();) {
        auto job = jobs_.find(*it);
        if (job == jobs_.end() || IsFinished(job->second->state) || job->second->started) {
            it = lane.queue.erase(it);   // đã huỷ / đã xoá / đã chạy bằng RunNow
            continue;
        }
        if (job->second->pauseRequested) {   // job tạm dừng khi chưa chạy không chặn lane
            ++it;
            continue;
        }
        const JobId id = *it;
        lane.queue.erase(it);
        return id;
    }
    return std::nullopt;
}

void JobQueue::LaneLoop(Lane& lane) {
    for (;;) {
        Job* job = nullptr;
        {
            std::unique_lock lock(mutex_);
            for (;;) {
                if (stopping_) return;
                if (auto id = TakeRunnable(lane)) {
                    job = jobs_[*id].get();
                    job->started = true;
                    break;
                }
                wakeCv_.wait(lock);
            }
        }
        RunJob(*job);
    }
}

// ---------------------------------------------------------------------------
// Thực thi job
// ---------------------------------------------------------------------------

void JobQueue::RunJob(Job& job) {
    try {
        switch (job.request.type) {
        case JobType::Copy:
        case JobType::Move:
            RunCopyOrMove(job);
            break;
        case JobType::Trash:
        case JobType::Delete:
            RunTrashOrDelete(job);
            break;
        }
    } catch (const std::exception& e) {
        RecordError(job, FsError{FsErrorCode::Unknown, {}, 0, e.what()});
        ++job.filesFailed;
    }

    {
        std::lock_guard lock(mutex_);
        job.currentFile.clear();
        if (job.cancel.IsCancelled()) job.state = JobState::Cancelled;
        else if (job.filesFailed > 0) job.state = JobState::Failed;
        else job.state = JobState::Completed;
    }
    wakeCv_.notify_all();
    host_.RequestRender();
}

void JobQueue::RunCopyOrMove(Job& job) {
    const JobRequest& req = job.request;
    const bool isMove = req.type == JobType::Move;
    std::vector<size_t> toScan;

    if (isMove) {
        // Cùng volume: thử rename cả file/thư mục (gần như tức thì).
        SetState(job, JobState::Running);
        auto targetVolume = fs_.GetVolume(req.targetDir);
        for (size_t i = 0; i < req.sources.size(); ++i) {
            if (job.cancel.IsCancelled()) return;
            const Path& src = req.sources[i];
            const Path dst = req.targetDir.Join(src.FileName());
            auto srcVolume = fs_.GetVolume(src);
            const bool sameVolume = targetVolume && srcVolume && !targetVolume->volumeId.empty() &&
                                    targetVolume->volumeId == srcVolume->volumeId;
            if (dst == src) {   // đã ở đúng chỗ
                ++job.filesTotal;
                ++job.filesDone;
                continue;
            }
            if (sameVolume && !IsUnder(req.targetDir, src) && !(req.targetDir == src)) {
                SetCurrentFile(job, src);
                auto moved = fs_.Move(src, dst, MoveOptions{}, job, job.cancel.Token());
                if (moved) {
                    ++job.filesTotal;
                    ++job.filesDone;
                    continue;
                }
                if (moved.Error().code == FsErrorCode::Cancelled) return;
                // AlreadyExists, NotSupported, lỗi khác: chuyển sang copy + xoá từng file,
                // nơi xung đột và lỗi được hỏi người dùng theo từng file.
            }
            toScan.push_back(i);
        }
    } else {
        for (size_t i = 0; i < req.sources.size(); ++i) toScan.push_back(i);
    }

    if (toScan.empty()) return;

    SetState(job, JobState::Scanning);
    std::vector<WorkItem> items;
    std::vector<bool> topClean(req.sources.size(), true);
    if (!Scan(job, toScan, items, topClean)) return;   // bị huỷ

    SetState(job, JobState::Running);
    ExecuteItems(job, items, topClean, isMove);

    if (isMove && !job.cancel.IsCancelled()) {
        // Xoá thư mục nguồn chỉ khi mọi thứ bên trong đã được chuyển thành công.
        for (size_t i : toScan) {
            if (!topClean[i]) continue;
            const Path& src = req.sources[i];
            auto st = fs_.Stat(src);
            if (!st || !(st->flags & EntryFlag_Directory)) continue;
            if (auto r = fs_.Delete(src, job.cancel.Token()); !r) {
                RecordError(job, r.Error());
                ++job.filesFailed;
            }
        }
    }
}

bool JobQueue::Scan(Job& job, const std::vector<size_t>& tops, std::vector<WorkItem>& items,
                    std::vector<bool>& topClean) {
    const JobRequest& req = job.request;
    for (size_t top : tops) {
        if (job.cancel.IsCancelled()) return false;
        const Path& src = req.sources[top];
        SetCurrentFile(job, src);

        auto st = fs_.Stat(src);
        if (!st) {
            RecordError(job, st.Error());
            ++job.filesFailed;
            topClean[top] = false;
            continue;
        }
        const bool isDir = (st->flags & EntryFlag_Directory) != 0;
        if (isDir && (req.targetDir == src || IsUnder(req.targetDir, src))) {
            // Không thể copy/move thư mục vào chính nó.
            RecordError(job, FsError{FsErrorCode::InvalidName, req.targetDir, 0, {}});
            ++job.filesFailed;
            topClean[top] = false;
            continue;
        }

        Path dst = req.targetDir.Join(src.FileName());
        if (dst == src) {   // copy vào chính thư mục chứa nó → "tên (2)"
            auto unique = UniqueName(dst);
            if (!unique) {
                RecordError(job, FsError{FsErrorCode::AlreadyExists, dst, 0, {}});
                ++job.filesFailed;
                topClean[top] = false;
                continue;
            }
            dst = *unique;
        }

        if (!isDir) {
            items.push_back(WorkItem{src, dst, false, st->size, top});
            job.bytesTotal += st->size;
            ++job.filesTotal;
            continue;
        }

        items.push_back(WorkItem{src, dst, true, 0, top});
        std::vector<std::pair<Path, Path>> stack{{src, dst}};
        while (!stack.empty()) {
            auto [dirSrc, dirDst] = std::move(stack.back());
            stack.pop_back();
            auto listing = fs_.Enumerate(dirSrc, job.cancel.Token());
            if (!listing) {
                if (job.cancel.IsCancelled()) return false;
                RecordError(job, listing.Error());
                ++job.filesFailed;
                topClean[top] = false;
                continue;
            }
            const DirectorySnapshot& snap = listing.Value();
            for (const FileEntry& e : snap.entries) {
                const std::string_view name = snap.Name(e);
                Path childSrc = dirSrc.Join(name);
                Path childDst = dirDst.Join(name);
                if (e.IsDirectory()) {
                    items.push_back(WorkItem{childSrc, childDst, true, 0, top});
                    stack.emplace_back(std::move(childSrc), std::move(childDst));
                } else {
                    items.push_back(WorkItem{std::move(childSrc), std::move(childDst), false, e.size, top});
                    job.bytesTotal += e.size;
                    ++job.filesTotal;
                }
            }
        }
    }
    return !job.cancel.IsCancelled();
}

void JobQueue::ExecuteItems(Job& job, const std::vector<WorkItem>& items, std::vector<bool>& topClean,
                            bool deleteSourceAfterCopy) {
    std::vector<Path> skippedDirs;   // thư mục không tạo được → bỏ qua mọi thứ bên trong
    const CancellationToken token = job.cancel.Token();

    auto finishFile = [&](const WorkItem& item) {
        job.completedBytes += item.size;
        job.bytesDone = job.completedBytes;
        ++job.filesDone;
    };

    for (const WorkItem& item : items) {
        if (job.cancel.IsCancelled()) return;
        WaitIfPaused(job);
        if (job.cancel.IsCancelled()) return;

        const bool insideSkipped = std::any_of(skippedDirs.begin(), skippedDirs.end(),
                                               [&](const Path& d) { return IsUnder(item.source, d); });
        if (insideSkipped) {
            if (!item.isDirectory) {
                ++job.filesSkipped;
                finishFile(item);
            }
            continue;
        }

        SetCurrentFile(job, item.source);
        Path target = item.target;

        if (item.isDirectory) {
            const Outcome o = Attempt(job, item.source, target, false, [&](const Path& t, bool) {
                auto r = fs_.MakeDirectory(t);
                if (!r && r.Error().code == FsErrorCode::AlreadyExists) return Result<void>{};   // gộp
                return r;
            });
            if (o == Outcome::Cancelled) return;
            if (o != Outcome::Done) {
                skippedDirs.push_back(item.source);
                topClean[item.top] = false;
                if (o == Outcome::Failed) ++job.filesFailed;
            }
            continue;
        }

        const Outcome o = Attempt(job, item.source, target, true, [&](const Path& t, bool overwrite) {
            CopyOptions options;
            options.overwrite = overwrite;
            return fs_.Copy(item.source, t, options, job, token);
        });

        switch (o) {
        case Outcome::Done:
            if (deleteSourceAfterCopy) {
                if (auto r = fs_.Delete(item.source, token); !r) {
                    RecordError(job, r.Error());
                    ++job.filesFailed;
                    topClean[item.top] = false;
                }
            }
            break;
        case Outcome::Skipped:
            ++job.filesSkipped;
            topClean[item.top] = false;
            break;
        case Outcome::Failed:
            ++job.filesFailed;
            topClean[item.top] = false;
            break;
        case Outcome::Cancelled:
            return;
        }
        finishFile(item);
    }
}

void JobQueue::RunTrashOrDelete(Job& job) {
    SetState(job, JobState::Running);
    const bool trash = job.request.type == JobType::Trash;
    const CancellationToken token = job.cancel.Token();
    job.filesTotal = job.request.sources.size();

    for (const Path& src : job.request.sources) {
        if (job.cancel.IsCancelled()) return;
        WaitIfPaused(job);
        SetCurrentFile(job, src);
        Path unused = src;
        const Outcome o = Attempt(job, src, unused, false, [&](const Path&, bool) {
            return trash ? fs_.Trash(src) : fs_.Delete(src, token);
        });
        if (o == Outcome::Cancelled) return;
        if (o == Outcome::Skipped) ++job.filesSkipped;
        if (o == Outcome::Failed) ++job.filesFailed;
        ++job.filesDone;
    }
}

JobQueue::Outcome JobQueue::Attempt(Job& job, const Path& source, Path& target,
                                    bool isNameConflictPossible, const Operation& op) {
    constexpr int kMaxTransientRetries = 3;
    bool overwrite = false;
    int transientRetries = 0;

    for (;;) {
        if (job.cancel.IsCancelled()) return Outcome::Cancelled;
        WaitIfPaused(job);

        auto r = op(target, overwrite);
        if (r) return Outcome::Done;
        const FsError error = r.Error();
        if (error.code == FsErrorCode::Cancelled || job.cancel.IsCancelled()) return Outcome::Cancelled;

        // Lỗi tạm thời: tự thử lại với backoff 100, 200, 400ms.
        const bool transient = error.code == FsErrorCode::InUse || error.code == FsErrorCode::NetworkUnavailable;
        if (transient && transientRetries < kMaxTransientRetries) {
            if (!SleepCancellable(job, 100ms * (1 << transientRetries))) return Outcome::Cancelled;
            ++transientRetries;
            continue;
        }

        RecordError(job, error);
        const bool nameConflict = isNameConflictPossible && error.code == FsErrorCode::AlreadyExists;
        auto decision = Decide(job, ConflictRequest{job.id, source, target, error});
        if (!decision) return Outcome::Failed;   // không có handler

        switch (decision->action) {
        case ConflictAction::Overwrite:
            if (nameConflict) overwrite = true;
            transientRetries = 0;
            continue;
        case ConflictAction::Rename:
            if (nameConflict) {
                auto unique = UniqueName(target);
                if (!unique) return Outcome::Failed;
                target = *unique;
            }
            transientRetries = 0;
            continue;
        case ConflictAction::Retry:
            transientRetries = 0;
            continue;
        case ConflictAction::Skip:
            return Outcome::Skipped;
        case ConflictAction::CancelJob:
            job.cancel.Cancel();
            return Outcome::Cancelled;
        }
    }
}

std::optional<ConflictDecision> JobQueue::Decide(Job& job, const ConflictRequest& request) {
    auto& policy = request.IsNameConflict() ? job.nameConflictPolicy : job.errorPolicy;
    if (policy) return policy;

    ConflictHandler handler;
    JobState previous;
    {
        std::lock_guard lock(mutex_);
        handler = conflictHandler_;
        if (!handler) return std::nullopt;
        previous = job.state;
        job.state = JobState::WaitingForUser;
    }
    host_.RequestRender();

    struct Pending {
        std::mutex                      mutex;
        std::condition_variable         cv;
        std::optional<ConflictDecision> decision;
    };
    auto pending = std::make_shared<Pending>();
    std::weak_ptr<int> weak = alive_;
    host_.PostToUI([weak, handler, request, pending] {
        if (weak.expired()) return;
        handler(request, [pending](ConflictDecision d) {
            {
                std::lock_guard lock(pending->mutex);
                if (pending->decision) return;
                pending->decision = d;
            }
            pending->cv.notify_all();
        });
    });

    ConflictDecision result{ConflictAction::CancelJob, false};
    {
        std::unique_lock lock(pending->mutex);
        while (!pending->decision && !job.cancel.IsCancelled() && !stopping_)
            pending->cv.wait_for(lock, 50ms);
        if (pending->decision) result = *pending->decision;
    }

    {
        std::lock_guard lock(mutex_);
        if (job.state == JobState::WaitingForUser) job.state = previous;
    }
    host_.RequestRender();

    if (result.applyToAll && result.action != ConflictAction::Retry) policy = result;
    return result;
}

// ---------------------------------------------------------------------------
// Tiện ích
// ---------------------------------------------------------------------------

void JobQueue::OnFileProgress(Job& job, uint64_t bytesInCurrentFile) {
    const uint64_t done = job.completedBytes + bytesInCurrentFile;
    job.bytesDone = done;
    {
        std::lock_guard lock(mutex_);
        auto& s = job.speedSamples;
        const auto now = Clock::now();
        if (s.empty() || now - s.back().first >= 100ms) s.emplace_back(now, done);
        while (s.size() > 2 && now - s.front().first > 3s) s.pop_front();
    }
    WaitIfPaused(job);
}

void JobQueue::WaitIfPaused(Job& job) {
    std::unique_lock lock(mutex_);
    if (!job.pauseRequested) return;
    const JobState previous = job.state;
    job.state = JobState::Paused;
    job.speedSamples.clear();
    host_.RequestRender();
    while (job.pauseRequested && !job.cancel.IsCancelled() && !stopping_) wakeCv_.wait_for(lock, 50ms);
    if (job.state == JobState::Paused) job.state = previous;
    host_.RequestRender();
}

bool JobQueue::SleepCancellable(Job& job, std::chrono::milliseconds duration) {
    const auto until = Clock::now() + duration;
    while (Clock::now() < until) {
        if (job.cancel.IsCancelled() || stopping_) return false;
        std::this_thread::sleep_for(std::min<Clock::duration>(10ms, until - Clock::now()));
    }
    return !job.cancel.IsCancelled();
}

void JobQueue::SetState(Job& job, JobState state) {
    {
        std::lock_guard lock(mutex_);
        job.state = state;
    }
    host_.RequestRender();
}

void JobQueue::SetCurrentFile(Job& job, const Path& path) {
    std::lock_guard lock(mutex_);
    job.currentFile = path.Str();
}

void JobQueue::RecordError(Job& job, const FsError& error) {
    std::lock_guard lock(mutex_);
    job.lastError = error;
}

std::optional<Path> JobQueue::UniqueName(const Path& wanted) {
    auto parent = wanted.Parent();
    if (!parent) return std::nullopt;
    const std::string_view name = wanted.FileName();
    const size_t dot = name.rfind('.');
    const bool hasExt = dot != std::string_view::npos && dot != 0;
    const std::string_view stem = hasExt ? name.substr(0, dot) : name;
    const std::string_view ext = hasExt ? name.substr(dot) : std::string_view{};

    for (int n = 2; n < 10000; ++n) {
        Utf8 candidate(stem);
        candidate += " (" + std::to_string(n) + ")";
        candidate += ext;
        Path p = parent->Join(candidate);
        auto st = fs_.Stat(p);
        if (!st && st.Error().code == FsErrorCode::NotFound) return p;
        if (!st) return std::nullopt;   // lỗi khác: không đoán được
    }
    return std::nullopt;
}
