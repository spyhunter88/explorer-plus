#include "JobQueue.h"

#include <algorithm>
#include <exception>
#include <set>

#include "ports/IAppHost.h"
#include "ports/IFileSystem.h"
#include "ports/ILaneLock.h"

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
    bool     isLink = false;   // symlink / junction: tạo lại liên kết, không đi vào trong
    uint64_t size = 0;
    size_t   top = 0;   // chỉ số trong request.sources
};

namespace {

// So khớp byte — chỉ dùng cho các đường dẫn Core tự dựng từ cùng một gốc (cùng cách viết).
bool IsUnder(const Path& child, const Path& parent) { return IsUnderKey(child.Str(), parent.Str()); }

} // namespace

// ---------------------------------------------------------------------------
// Vòng đời
// ---------------------------------------------------------------------------

JobQueue::JobQueue(IFileSystem& fs, IAppHost& host, ILaneLock* laneLock)
    : fs_(fs), host_(host), laneLock_(laneLock) {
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

std::optional<JobId> JobQueue::PeekRunnable(Lane& lane) {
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
        return *it;
    }
    return std::nullopt;
}

void JobQueue::LaneLoop(Lane& lane) {
    using namespace std::chrono_literals;
    for (;;) {
        Job* job = nullptr;
        Utf8 lockKey;   // khoá liên tiến trình đang giữ (rỗng: không giữ)
        // Không giữ khoá liên tiến trình khi không có việc: cửa sổ khác đang chờ cùng ổ.
        auto releaseLaneLock = [&] {
            if (!lockKey.empty()) laneLock_->Release(lockKey);
            lockKey.clear();
        };
        {
            std::unique_lock lock(mutex_);
            for (;;) {
                if (stopping_) {
                    releaseLaneLock();
                    return;
                }
                const auto id = PeekRunnable(lane);
                if (!id) {
                    releaseLaneLock();
                    wakeCv_.wait(lock);
                    continue;
                }
                Job& candidate = *jobs_[*id];
                const Utf8 key = candidate.laneKey;
                if (laneLock_ && key != "?" && lockKey.empty()) {
                    // Chờ lane của các cửa sổ khác (tiến trình khác) ngoài khoá; job vẫn Queued, nên huỷ /
                    // tạm dừng / RunNow trong lúc chờ hoạt động như với job còn trong hàng đợi.
                    lock.unlock();
                    const bool got = laneLock_->TryAcquire(key, 100ms);
                    lock.lock();
                    if (got) lockKey = key;
                    continue;   // kiểm tra lại: job có thể đã bị huỷ / chạy bằng RunNow trong lúc chờ
                }
                auto& q = lane.queue;
                q.erase(std::remove(q.begin(), q.end(), *id), q.end());
                job = &candidate;
                job->started = true;
                break;
            }
        }
        RunJob(*job);
        releaseLaneLock();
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
            RunTrash(job);
            break;
        case JobType::Delete:
            RunDelete(job);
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
        const Utf8 targetKey = fs_.PathKey(req.targetDir);
        for (size_t i = 0; i < req.sources.size(); ++i) {
            if (job.cancel.IsCancelled()) return;
            const Path& src = req.sources[i];
            const Path dst = req.targetDir.Join(src.FileName());
            auto srcVolume = fs_.GetVolume(src);
            const bool sameVolume = targetVolume && srcVolume && !targetVolume->volumeId.empty() &&
                                    targetVolume->volumeId == srcVolume->volumeId;
            const Utf8 srcKey = fs_.PathKey(src);
            if (fs_.PathKey(dst) == srcKey) {   // đã ở đúng chỗ
                ++job.filesTotal;
                ++job.filesDone;
                continue;
            }
            if (sameVolume && !IsUnderKey(targetKey, srcKey) && targetKey != srcKey) {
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
    const Utf8 targetKey = fs_.PathKey(req.targetDir);
    for (size_t top : tops) {
        if (job.cancel.IsCancelled()) return false;
        const Path& src = req.sources[top];
        const Utf8 srcKey = fs_.PathKey(src);
        SetCurrentFile(job, src);

        auto st = fs_.Stat(src);
        if (!st) {
            RecordError(job, st.Error());
            ++job.filesFailed;
            topClean[top] = false;
            continue;
        }
        const bool isLink = (st->flags & EntryFlag_Symlink) != 0;
        const bool isDir = (st->flags & EntryFlag_Directory) != 0 && !isLink;
        if (isDir && (targetKey == srcKey || IsUnderKey(targetKey, srcKey))) {
            // Không thể copy/move thư mục vào chính nó.
            RecordError(job, FsError{FsErrorCode::InvalidName, req.targetDir, 0, {}});
            ++job.filesFailed;
            topClean[top] = false;
            continue;
        }

        Path dst = req.targetDir.Join(src.FileName());
        if (fs_.PathKey(dst) == srcKey) {   // copy vào chính thư mục chứa nó → "tên (2)"
            auto unique = UniqueName(dst);
            if (!unique) {
                RecordError(job, FsError{FsErrorCode::AlreadyExists, dst, 0, {}});
                ++job.filesFailed;
                topClean[top] = false;
                continue;
            }
            dst = *unique;
        }

        if (isLink) {
            items.push_back(WorkItem{src, dst, false, true, 0, top});
            ++job.filesTotal;
            continue;
        }
        if (!isDir) {
            items.push_back(WorkItem{src, dst, false, false, st->size, top});
            job.bytesTotal += st->size;
            ++job.filesTotal;
            continue;
        }

        items.push_back(WorkItem{src, dst, true, false, 0, top});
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
                if (e.flags & EntryFlag_Symlink) {
                    // Liên kết: không bao giờ đi vào trong (junction trỏ vòng, hay move khác ổ xoá nhầm
                    // dữ liệu thật phía sau liên kết).
                    items.push_back(WorkItem{std::move(childSrc), std::move(childDst), false, true, 0, top});
                    ++job.filesTotal;
                } else if (e.IsDirectory()) {
                    items.push_back(WorkItem{childSrc, childDst, true, false, 0, top});
                    stack.emplace_back(std::move(childSrc), std::move(childDst));
                } else {
                    items.push_back(WorkItem{std::move(childSrc), std::move(childDst), false, false, e.size, top});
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
            if (item.isLink) {
                if (overwrite) {   // liên kết không ghi đè được tại chỗ: gỡ đích rồi tạo lại
                    auto removed = fs_.Delete(t, token);
                    if (!removed && removed.Error().code != FsErrorCode::NotFound) return removed;
                }
                return fs_.CopyLink(item.source, t);
            }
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

// Thùng rác: cả lô qua IFileSystem::TrashMany (Windows gom nhiều mục vào một IFileOperation), rồi mới
// xử lý các mục lỗi: mục không vào được Thùng rác hỏi chung một lần, lỗi khác hỏi Thử lại / Bỏ qua từng mục.
void JobQueue::RunTrash(Job& job) {
    SetState(job, JobState::Running);
    const std::vector<Path>& sources = job.request.sources;
    const CancellationToken token = job.cancel.Token();
    job.filesTotal = sources.size();

    struct Sink final : ITrashSink {
        JobQueue& queue;
        Job&      job;
        std::vector<std::pair<size_t, FsError>> failed;
        Sink(JobQueue& q, Job& j) : queue(q), job(j) {}
        bool OnItemDone(size_t index, const Result<void>& result) override {
            if (result) ++job.filesDone;
            else failed.emplace_back(index, result.Error());
            queue.SetCurrentFile(job, job.request.sources[index]);
            queue.WaitIfPaused(job);
            return !job.cancel.IsCancelled();
        }
    } sink(*this, job);

    (void)fs_.TrashMany(sources, sink, token);
    if (job.cancel.IsCancelled()) return;

    std::vector<size_t> noBin;   // không vào được Thùng rác
    std::vector<std::pair<size_t, FsError>> others;
    for (auto& f : sink.failed) {
        if (f.second.code == FsErrorCode::NotSupported) noBin.push_back(f.first);
        else others.push_back(std::move(f));
    }

    if (!noBin.empty()) {
        ConflictRequest request{job.id, sources[noBin.front()], Path(), {}};
        for (const auto& f : sink.failed)
            if (f.first == noBin.front()) request.error = f.second;
        request.itemCount = noBin.size();
        RecordError(job, request.error);
        // Câu hỏi này không được thành chính sách "áp dụng cho tất cả" cho các lỗi khác (Overwrite ở đây
        // nghĩa là xoá vĩnh viễn, với lỗi thường sẽ thành thử lại vô hạn).
        const auto savedPolicy = job.errorPolicy;
        const auto decision = Decide(job, request);
        job.errorPolicy = savedPolicy;
        const ConflictAction action = decision ? decision->action : ConflictAction::Skip;
        if (action == ConflictAction::CancelJob) {
            job.cancel.Cancel();
            return;
        }
        for (size_t i : noBin) {
            if (job.cancel.IsCancelled()) return;
            if (action != ConflictAction::Overwrite) {
                decision ? ++job.filesSkipped : ++job.filesFailed;
                ++job.filesDone;
                continue;
            }
            WaitIfPaused(job);
            SetCurrentFile(job, sources[i]);
            Path unused = sources[i];
            const Outcome o = Attempt(job, sources[i], unused, false,
                                      [&](const Path&, bool) { return fs_.Delete(sources[i], token); });
            if (o == Outcome::Cancelled) return;
            if (o == Outcome::Skipped) ++job.filesSkipped;
            if (o == Outcome::Failed) ++job.filesFailed;
            ++job.filesDone;
        }
    }

    for (const auto& [i, error] : others) {
        if (job.cancel.IsCancelled()) return;
        WaitIfPaused(job);
        SetCurrentFile(job, sources[i]);
        Path unused = sources[i];
        // Attempt thử lại một lần ngay (lỗi tạm thời có thể đã hết) rồi mới hỏi.
        const Outcome o = Attempt(job, sources[i], unused, false, [&](const Path&, bool) { return fs_.Trash(sources[i]); });
        if (o == Outcome::Cancelled) return;
        if (o == Outcome::Skipped) ++job.filesSkipped;
        if (o == Outcome::Failed) ++job.filesFailed;
        ++job.filesDone;
    }
}

// Xoá vĩnh viễn: liệt kê trước để có tổng số mục, rồi xoá từng mục (con trước, thư mục sau) — tiến độ,
// tạm dừng, huỷ giữa chừng; mục lỗi hỏi Thử lại / Bỏ qua thay vì hỏng cả cây. Thư mục còn mục bị bỏ qua
// / lỗi bên trong thì giữ lại (không xoá đệ quy).
void JobQueue::RunDelete(Job& job) {
    SetState(job, JobState::Scanning);
    const CancellationToken token = job.cancel.Token();

    struct Item {
        Path path;
        bool directory;
    };
    std::vector<Item> items;
    std::set<Utf8> keep;   // thư mục không được xoá vì bên trong còn mục

    for (const Path& top : job.request.sources) {
        if (job.cancel.IsCancelled()) return;
        SetCurrentFile(job, top);
        auto st = fs_.Stat(top);
        if (!st) {
            RecordError(job, st.Error());
            ++job.filesFailed;
            continue;
        }
        // Liên kết (symlink / junction) tới thư mục: chỉ xoá liên kết, không đi vào bên trong.
        const bool isDir = (st->flags & EntryFlag_Directory) && !(st->flags & EntryFlag_Symlink);
        items.push_back(Item{top, isDir});
        ++job.filesTotal;
        if (!isDir) continue;

        std::vector<Path> stack{top};
        while (!stack.empty()) {
            const Path dir = std::move(stack.back());
            stack.pop_back();
            auto listing = fs_.Enumerate(dir, token);
            if (!listing) {
                if (job.cancel.IsCancelled()) return;
                RecordError(job, listing.Error());
                ++job.filesFailed;
                keep.insert(dir.Str());
                continue;
            }
            const DirectorySnapshot& snap = listing.Value();
            for (const FileEntry& e : snap.entries) {
                Path child = dir.Join(snap.Name(e));
                const bool childDir = e.IsDirectory() && !(e.flags & EntryFlag_Symlink);
                if (childDir) stack.push_back(child);
                items.push_back(Item{std::move(child), childDir});
                ++job.filesTotal;
            }
        }
    }

    SetState(job, JobState::Running);
    auto keepParent = [&](const Path& p) {
        if (auto parent = p.Parent()) keep.insert(parent->Str());
    };
    // Thứ tự ngược với lúc liệt kê: mọi mục con đứng trước thư mục chứa nó.
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        if (job.cancel.IsCancelled()) return;
        WaitIfPaused(job);
        if (job.cancel.IsCancelled()) return;
        const Item& item = *it;
        if (item.directory && keep.count(item.path.Str())) {   // lý do đã được báo ở mục con
            keepParent(item.path);
            ++job.filesDone;
            continue;
        }
        SetCurrentFile(job, item.path);
        Path unused = item.path;
        const Outcome o = Attempt(job, item.path, unused, false,
                                  [&](const Path&, bool) { return fs_.Delete(item.path, token); });
        if (o == Outcome::Cancelled) return;
        if (o == Outcome::Skipped) {
            ++job.filesSkipped;
            keepParent(item.path);
        } else if (o == Outcome::Failed) {
            ++job.filesFailed;
            keepParent(item.path);
        }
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
