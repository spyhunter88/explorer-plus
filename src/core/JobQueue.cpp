#include "JobQueue.h"

#include <algorithm>
#include <exception>

#include "ports/IAppHost.h"
#include "ports/IFileSystem.h"
#include "ports/ILaneLock.h"

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

// Đích của nguồn thứ i: targets[i] nếu job có danh sách đích riêng, ngược lại targetDir/<tên nguồn>.
Path TargetOf(const JobRequest& r, size_t i) {
    return r.targets.empty() ? r.targetDir.Join(r.sources[i].FileName()) : r.targets[i];
}

Path TargetDirOf(const JobRequest& r, size_t i) {
    if (r.targets.empty()) return r.targetDir;
    auto parent = r.targets[i].Parent();
    return parent ? *parent : Path();
}

} // namespace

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
    std::vector<Path>               placed;   // theo nguồn: chỗ mục gốc nằm sau khi xong (rỗng: chưa xong / lỗi)
    std::vector<uint8_t>            merged;   // theo nguồn: thư mục gộp vào thư mục đã có (không hoàn tác được)

    // --- Đọc từ mọi luồng ---
    std::atomic<uint64_t> bytesDone{0}, bytesTotal{0};
    std::atomic<uint64_t> filesDone{0}, filesTotal{0}, filesSkipped{0}, filesFailed{0};

    void OnProgress(uint64_t done, uint64_t) override { owner->OnFileProgress(*this, done); }
};

struct JobQueue::Lane {
    Utf8              key;
    std::deque<JobId> queue;
    std::thread       thread;
};

// Một mục đã quét của copy/move/delete. Thay cho hai Path đầy đủ mỗi mục: một triệu file với đường dẫn
// ~100 ký tự từng tốn vài trăm MB trước khi copy byte đầu tiên.
struct JobQueue::ScanNode {
    static constexpr uint32_t kNoParent = UINT32_MAX;
    enum Kind : uint8_t { File, Directory, Link };

    uint32_t parent = kNoParent;   // kNoParent: mục gốc = request.sources[top]
    uint32_t nameOffset = 0;       // vào ScanTree::names (mục gốc: không dùng)
    uint32_t nameLength = 0;
    uint32_t top = 0;              // chỉ số trong request.sources
    Kind     kind = File;
    uint64_t size = 0;
};

struct JobQueue::ScanTree {
    std::vector<ScanNode> nodes;      // cha luôn đứng trước con
    std::string           names;
    std::vector<Path>     topTargets; // đích của từng mục gốc (sau khi đổi tên "(2)"); rỗng với delete

    uint32_t Add(uint32_t parent, std::string_view name, ScanNode::Kind kind, size_t top, uint64_t size) {
        ScanNode n;
        n.parent = parent;
        n.nameOffset = static_cast<uint32_t>(names.size());
        n.nameLength = static_cast<uint32_t>(name.size());
        n.top = static_cast<uint32_t>(top);
        n.kind = kind;
        n.size = size;
        names.append(name);
        nodes.push_back(n);
        return static_cast<uint32_t>(nodes.size() - 1);
    }

    std::string_view NameOf(uint32_t i) const {
        return std::string_view(names).substr(nodes[i].nameOffset, nodes[i].nameLength);
    }

    // Dựng đường dẫn bằng cách đi ngược lên mục gốc.
    void Build(uint32_t i, const JobRequest& req, Path* source, Path* target) const {
        std::vector<uint32_t> chain;
        uint32_t cur = i;
        while (nodes[cur].parent != ScanNode::kNoParent) {
            chain.push_back(cur);
            cur = nodes[cur].parent;
        }
        const uint32_t top = nodes[cur].top;
        Path s = req.sources[top];
        Path t = top < topTargets.size() ? topTargets[top] : Path();
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            if (source) s = s.Join(NameOf(*it));
            if (target && !t.Empty()) t = t.Join(NameOf(*it));
        }
        if (source) *source = std::move(s);
        if (target) *target = std::move(t);
    }

    Path SourceOf(uint32_t i, const JobRequest& req) const {
        Path s;
        Build(i, req, &s, nullptr);
        return s;
    }

    // Các mục con của cùng một thư mục nằm liền nhau → nhớ đường dẫn của cha gần nhất.
    struct PathCache {
        uint32_t parent = ScanNode::kNoParent;
        Path     source, target;
    };

    void PathsOf(uint32_t i, const JobRequest& req, PathCache& cache, Path& source, Path& target) const {
        const uint32_t p = nodes[i].parent;
        if (p == ScanNode::kNoParent) {
            Build(i, req, &source, &target);
            return;
        }
        if (cache.parent != p) {
            Build(p, req, &cache.source, &cache.target);
            cache.parent = p;
        }
        source = cache.source.Join(NameOf(i));
        target = cache.target.Empty() ? Path() : cache.target.Join(NameOf(i));
    }
};

// ---------------------------------------------------------------------------
// Vòng đời
// ---------------------------------------------------------------------------

JobQueue::JobQueue(IFileSystem& fs, IAppHost& host, ILaneLock* laneLock, std::chrono::milliseconds laneIdle)
    : fs_(fs), host_(host), laneLock_(laneLock), laneIdle_(laneIdle) {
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
    for (auto& [id, t] : detached_)
        if (t.joinable()) t.join();
    for (auto& t : retiredLanes_)
        if (t.joinable()) t.join();
}

void JobQueue::ReapThreads() {
    std::vector<std::thread> done;
    {
        std::lock_guard lock(mutex_);
        for (const std::thread::id id : detachedDone_) {
            if (auto it = detached_.find(id); it != detached_.end()) {
                done.push_back(std::move(it->second));
                detached_.erase(it);
            }
        }
        detachedDone_.clear();
        for (auto& t : retiredLanes_) done.push_back(std::move(t));
        retiredLanes_.clear();
    }
    // Ngoài khoá: các luồng này đã báo xong (chỉ còn thoát khỏi hàm), join gần như tức thì.
    for (auto& t : done)
        if (t.joinable()) t.join();
}

size_t JobQueue::WorkerThreadCount() const {
    std::lock_guard lock(mutex_);
    return lanes_.size() + detached_.size() + retiredLanes_.size();
}

// ---------------------------------------------------------------------------
// API công khai
// ---------------------------------------------------------------------------

void JobQueue::SetConflictHandler(ConflictHandler handler) {
    std::lock_guard lock(mutex_);
    conflictHandler_ = std::move(handler);
}

void JobQueue::SetFinishedHandler(FinishedHandler handler) {
    std::lock_guard lock(mutex_);
    finishedHandler_ = std::move(handler);
}

JobId JobQueue::Submit(JobRequest request) {
    ReapThreads();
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
    ReapThreads();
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
    const bool writesToTarget =
        request.type == JobType::Copy || request.type == JobType::Move || request.type == JobType::Restore;
    Path where;
    if (writesToTarget && !request.targets.empty()) where = TargetDirOf(request, 0);
    else if (writesToTarget) where = request.targetDir;
    else if (!request.sources.empty()) where = request.sources.front();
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
                lane->key = key;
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
    // Đang giữ mutex_: luồng mới chỉ ghi detachedDone_ (cũng dưới mutex_) sau khi đã được đưa vào detached_.
    std::thread t([this, raw] {
        RunJob(*raw);
        std::lock_guard lock(mutex_);
        detachedDone_.push_back(std::this_thread::get_id());
    });
    const std::thread::id id = t.get_id();
    detached_.emplace(id, std::move(t));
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
                    if (wakeCv_.wait_for(lock, laneIdle_) == std::cv_status::timeout && !stopping_ && lane.queue.empty()) {
                        // Rảnh quá lâu: tự gỡ lane (router tạo lại khi có job mới cho ổ này). Không tự join được
                        // chính mình → chuyển handle sang retiredLanes_ để ReapThreads / destructor join.
                        auto it = lanes_.find(lane.key);
                        if (it != lanes_.end() && it->second.get() == &lane) {
                            retiredLanes_.push_back(std::move(lane.thread));
                            lanes_.erase(it);   // huỷ `lane` — không chạm vào nó nữa
                            return;
                        }
                    }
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
    const JobRequest& req = job.request;
    job.placed.assign(req.sources.size(), Path());
    job.merged.assign(req.sources.size(), 0);
    const bool needsTargets = req.type == JobType::Rename || req.type == JobType::Restore;
    try {
        if ((needsTargets || !req.targets.empty()) && req.targets.size() != req.sources.size()) {
            RecordError(job, FsError{FsErrorCode::InvalidName, {}, 0, "The job's targets don't match its sources"});
            ++job.filesFailed;
        } else {
            switch (req.type) {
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
            case JobType::Rename:
            case JobType::Restore:
                RunRenameOrRestore(job);
                break;
            }
        }
    } catch (const std::exception& e) {
        RecordError(job, FsError{FsErrorCode::Unknown, {}, 0, e.what()});
        ++job.filesFailed;
    }
    ReportFinished(job);
    wakeCv_.notify_all();
    host_.RequestRender();
}

// Đặt trạng thái cuối và báo FinishedHandler. Sau khi trạng thái thành "đã kết thúc", ClearFinished trên UI thread
// có thể huỷ job bất cứ lúc nào: kết quả được dựng trước, và job không được chạm tới sau khi nhả khoá.
void JobQueue::ReportFinished(Job& job) {
    JobResult result;
    result.id = job.id;
    result.type = job.request.type;
    for (size_t i = 0; i < job.placed.size(); ++i)
        if (!job.placed[i].Empty() && !job.merged[i]) result.items.push_back({job.request.sources[i], job.placed[i]});

    FinishedHandler handler;
    {
        std::lock_guard lock(mutex_);
        job.currentFile.clear();
        if (job.cancel.IsCancelled()) job.state = JobState::Cancelled;
        else if (job.filesFailed > 0) job.state = JobState::Failed;
        else job.state = JobState::Completed;
        result.state = job.state;
        handler = finishedHandler_;
    }
    if (!handler) return;
    std::weak_ptr<int> weak = alive_;
    host_.PostToUI([weak, handler = std::move(handler), result = std::move(result)] {
        if (!weak.expired()) handler(result);
    });
}

void JobQueue::RunCopyOrMove(Job& job) {
    const JobRequest& req = job.request;
    const bool isMove = req.type == JobType::Move;
    std::vector<size_t> toScan;

    const bool explicitTargets = !req.targets.empty();
    if (explicitTargets)
        for (size_t i = 0; i < req.sources.size(); ++i) EnsureParent(req.targets[i]);

    if (isMove) {
        // Cùng volume: thử rename cả file/thư mục (gần như tức thì).
        SetState(job, JobState::Running);
        std::optional<VolumeInfo> targetVolume;
        Path volumeOf;   // thư mục đích của targetVolume
        for (size_t i = 0; i < req.sources.size(); ++i) {
            if (job.cancel.IsCancelled()) return;
            const Path& src = req.sources[i];
            const Path dst = TargetOf(req, i);
            const Path dstDir = TargetDirOf(req, i);
            if (i == 0 || !(dstDir == volumeOf)) {
                auto v = fs_.GetVolume(dstDir);
                targetVolume = v ? std::optional<VolumeInfo>(v.Value()) : std::nullopt;
                volumeOf = dstDir;
            }
            const Utf8 targetKey = fs_.PathKey(dstDir);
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
                    job.placed[i] = dst;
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
    ScanTree tree;
    std::vector<bool> topClean(req.sources.size(), true);
    if (!Scan(job, toScan, tree, topClean)) return;   // bị huỷ

    SetState(job, JobState::Running);
    ExecuteItems(job, tree, topClean, isMove);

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
                topClean[i] = false;
            }
        }
    }
    for (size_t i : toScan)
        if (!topClean[i]) job.placed[i] = Path();   // chỉ báo mục gốc đã xong trọn vẹn
}

bool JobQueue::Scan(Job& job, const std::vector<size_t>& tops, ScanTree& tree, std::vector<bool>& topClean) {
    const JobRequest& req = job.request;
    tree.topTargets.resize(req.sources.size());
    for (size_t top : tops) {
        if (job.cancel.IsCancelled()) return false;
        const Path& src = req.sources[top];
        const Path targetDir = TargetDirOf(req, top);
        const Utf8 targetKey = fs_.PathKey(targetDir);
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
            RecordError(job, FsError{FsErrorCode::InvalidName, targetDir, 0, {}});
            ++job.filesFailed;
            topClean[top] = false;
            continue;
        }

        Path dst = TargetOf(req, top);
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
        tree.topTargets[top] = dst;

        const ScanNode::Kind kind = isLink ? ScanNode::Link : isDir ? ScanNode::Directory : ScanNode::File;
        const uint32_t root = tree.Add(ScanNode::kNoParent, {}, kind, top, isDir || isLink ? 0 : st->size);
        if (!isDir) {
            job.bytesTotal += isLink ? 0 : st->size;
            ++job.filesTotal;
            continue;
        }

        // Duyệt theo chiều sâu; con của một thư mục được thêm liền nhau ngay khi thư mục được liệt kê, nên chỉ số
        // của cha luôn nhỏ hơn của con (ExecuteItems / RunDelete dựa vào điều này).
        std::vector<uint32_t> stack{root};
        while (!stack.empty()) {
            const uint32_t dir = stack.back();
            stack.pop_back();
            const Path dirSrc = tree.SourceOf(dir, req);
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
                if (e.flags & EntryFlag_Symlink) {
                    // Liên kết: không bao giờ đi vào trong (junction trỏ vòng, hay move khác ổ xoá nhầm
                    // dữ liệu thật phía sau liên kết).
                    tree.Add(dir, name, ScanNode::Link, top, 0);
                    ++job.filesTotal;
                } else if (e.IsDirectory()) {
                    stack.push_back(tree.Add(dir, name, ScanNode::Directory, top, 0));
                } else {
                    tree.Add(dir, name, ScanNode::File, top, e.size);
                    job.bytesTotal += e.size;
                    ++job.filesTotal;
                }
            }
        }
    }
    return !job.cancel.IsCancelled();
}

void JobQueue::ExecuteItems(Job& job, const ScanTree& tree, std::vector<bool>& topClean, bool deleteSourceAfterCopy) {
    const JobRequest& req = job.request;
    const CancellationToken token = job.cancel.Token();
    // Thư mục không tạo được → bỏ qua mọi thứ bên trong (cha luôn đứng trước con).
    std::vector<uint8_t> skipped(tree.nodes.size(), 0);
    ScanTree::PathCache cache;

    auto finishFile = [&](const ScanNode& node) {
        job.completedBytes += node.size;
        job.bytesDone = job.completedBytes;
        ++job.filesDone;
    };

    for (uint32_t i = 0; i < tree.nodes.size(); ++i) {
        if (job.cancel.IsCancelled()) return;
        WaitIfPaused(job);
        if (job.cancel.IsCancelled()) return;

        const ScanNode& node = tree.nodes[i];
        if (node.parent != ScanNode::kNoParent && skipped[node.parent]) {
            skipped[i] = 1;
            if (node.kind != ScanNode::Directory) {
                ++job.filesSkipped;
                finishFile(node);
            }
            continue;
        }

        Path source, target;
        tree.PathsOf(i, req, cache, source, target);
        SetCurrentFile(job, source);

        const bool isTop = node.parent == ScanNode::kNoParent;
        if (node.kind == ScanNode::Directory) {
            bool existed = false;
            const Outcome o = Attempt(job, source, target, false, [&](const Path& t, bool) {
                auto r = fs_.MakeDirectory(t);
                if (!r && r.Error().code == FsErrorCode::AlreadyExists) {   // gộp
                    existed = true;
                    return Result<void>{};
                }
                return r;
            });
            if (o == Outcome::Done && isTop) {
                job.placed[node.top] = target;
                if (existed) job.merged[node.top] = 1;
            }
            if (o == Outcome::Cancelled) return;
            if (o != Outcome::Done) {
                skipped[i] = 1;
                topClean[node.top] = false;
                if (o == Outcome::Failed) ++job.filesFailed;
            }
            continue;
        }

        const bool isLink = node.kind == ScanNode::Link;
        const Outcome o = Attempt(job, source, target, true, [&](const Path& t, bool overwrite) {
            if (isLink) {
                if (overwrite) {   // liên kết không ghi đè được tại chỗ: gỡ đích rồi tạo lại
                    auto removed = fs_.Delete(t, token);
                    if (!removed && removed.Error().code != FsErrorCode::NotFound) return removed;
                }
                return fs_.CopyLink(source, t);
            }
            CopyOptions options;
            options.overwrite = overwrite;
            return fs_.Copy(source, t, options, job, token);
        });

        switch (o) {
        case Outcome::Done:
            if (isTop) job.placed[node.top] = target;   // kể cả tên mới khi chọn Keep both
            if (deleteSourceAfterCopy) {
                if (auto r = fs_.Delete(source, token); !r) {
                    RecordError(job, r.Error());
                    ++job.filesFailed;
                    topClean[node.top] = false;
                }
            }
            break;
        case Outcome::Skipped:
            ++job.filesSkipped;
            topClean[node.top] = false;
            break;
        case Outcome::Failed:
            ++job.filesFailed;
            topClean[node.top] = false;
            break;
        case Outcome::Cancelled:
            return;
        }
        finishFile(node);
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
        void OnItemTrashedAs(size_t index, const Path& trashed) override {
            if (index < job.placed.size()) job.placed[index] = trashed;
        }
        bool OnItemDone(size_t index, const Result<void>& result) override {
            if (result) ++job.filesDone;
            else failed.emplace_back(index, result.Error());
            if (!result && index < job.placed.size()) job.placed[index] = Path();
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
    const JobRequest& req = job.request;

    // Cây nén như copy (ScanTree): mỗi mục là chỉ số cha + tên, không phải một Path đầy đủ.
    ScanTree tree;
    std::vector<uint8_t> keep;   // thư mục không được xoá vì bên trong còn mục (theo chỉ số nút)

    for (size_t top = 0; top < req.sources.size(); ++top) {
        if (job.cancel.IsCancelled()) return;
        const Path& topPath = req.sources[top];
        SetCurrentFile(job, topPath);
        auto st = fs_.Stat(topPath);
        if (!st) {
            RecordError(job, st.Error());
            ++job.filesFailed;
            continue;
        }
        // Liên kết (symlink / junction) tới thư mục: chỉ xoá liên kết, không đi vào bên trong.
        const bool isDir = (st->flags & EntryFlag_Directory) && !(st->flags & EntryFlag_Symlink);
        const uint32_t root =
            tree.Add(ScanNode::kNoParent, {}, isDir ? ScanNode::Directory : ScanNode::File, top, 0);
        keep.push_back(0);
        ++job.filesTotal;
        if (!isDir) continue;

        std::vector<uint32_t> stack{root};
        while (!stack.empty()) {
            const uint32_t dir = stack.back();
            stack.pop_back();
            auto listing = fs_.Enumerate(tree.SourceOf(dir, req), token);
            if (!listing) {
                if (job.cancel.IsCancelled()) return;
                RecordError(job, listing.Error());
                ++job.filesFailed;
                keep[dir] = 1;
                continue;
            }
            const DirectorySnapshot& snap = listing.Value();
            for (const FileEntry& e : snap.entries) {
                const bool childDir = e.IsDirectory() && !(e.flags & EntryFlag_Symlink);
                const uint32_t child = tree.Add(dir, snap.Name(e), childDir ? ScanNode::Directory : ScanNode::File,
                                                top, 0);
                keep.push_back(0);
                if (childDir) stack.push_back(child);
                ++job.filesTotal;
            }
        }
    }

    SetState(job, JobState::Running);
    auto keepParent = [&](uint32_t i) {
        if (tree.nodes[i].parent != ScanNode::kNoParent) keep[tree.nodes[i].parent] = 1;
    };
    ScanTree::PathCache cache;
    // Thứ tự ngược với lúc liệt kê: mọi mục con đứng trước thư mục chứa nó.
    for (uint32_t i = static_cast<uint32_t>(tree.nodes.size()); i-- > 0;) {
        if (job.cancel.IsCancelled()) return;
        WaitIfPaused(job);
        if (job.cancel.IsCancelled()) return;
        const ScanNode& node = tree.nodes[i];
        if (node.kind == ScanNode::Directory && keep[i]) {   // lý do đã được báo ở mục con
            keepParent(i);
            ++job.filesDone;
            continue;
        }
        Path path, unused;
        tree.PathsOf(i, req, cache, path, unused);
        SetCurrentFile(job, path);
        Path target = path;
        const Outcome o = Attempt(job, path, target, false,
                                  [&](const Path&, bool) { return fs_.Delete(path, token); });
        if (o == Outcome::Cancelled) return;
        if (o == Outcome::Skipped) {
            ++job.filesSkipped;
            keepParent(i);
        } else if (o == Outcome::Failed) {
            ++job.filesFailed;
            keepParent(i);
        }
        ++job.filesDone;
    }
}

// Đổi tên / khôi phục từ Thùng rác (hoàn tác): mỗi nguồn tới đúng đích của nó. Trùng tên hỏi như copy (Replace /
// Keep both / Skip). Replace một thư mục không làm được: báo lỗi (Thử lại / Bỏ qua) thay vì hỏi lại mãi.
void JobQueue::RunRenameOrRestore(Job& job) {
    SetState(job, JobState::Running);
    const JobRequest& req = job.request;
    const bool restore = req.type == JobType::Restore;
    const CancellationToken token = job.cancel.Token();
    job.filesTotal = req.sources.size();
    for (size_t i = 0; i < req.sources.size(); ++i) {
        if (job.cancel.IsCancelled()) return;
        WaitIfPaused(job);
        if (job.cancel.IsCancelled()) return;
        const Path& source = req.sources[i];
        Path target = req.targets[i];
        // Khôi phục: nguồn mang tên nội bộ của Thùng rác ("$R1A2B3C.txt") nên hiện tên gốc.
        SetCurrentFile(job, restore ? target : source);
        if (restore) EnsureParent(target);
        const Outcome o = Attempt(job, source, target, true, [&](const Path& t, bool overwrite) -> Result<void> {
            Result<void> r;
            if (restore) r = fs_.RestoreFromTrash(source, t, overwrite);
            else if (overwrite) r = fs_.Move(source, t, MoveOptions{true}, job, token);
            else r = fs_.Rename(source, t.FileName());
            if (!r && overwrite && r.Error().code == FsErrorCode::AlreadyExists)
                return MakeUnexpected(FsError{FsErrorCode::NotSupported, t, 0, "A folder can't be replaced"});
            return r;
        });
        if (o == Outcome::Cancelled) return;
        if (o == Outcome::Done) job.placed[i] = target;
        else if (o == Outcome::Skipped) ++job.filesSkipped;
        else ++job.filesFailed;
        ++job.filesDone;
    }
}

void JobQueue::EnsureParent(const Path& path) {
    std::vector<Path> missing;   // từ trong ra ngoài
    for (auto p = path.Parent(); p && !p->Empty() && missing.size() < 256; p = p->Parent()) {
        auto st = fs_.Stat(*p);
        if (st) break;
        if (st.Error().code != FsErrorCode::NotFound) return;   // không đoán được: để thao tác chính báo lỗi
        missing.push_back(*p);
    }
    for (auto it = missing.rbegin(); it != missing.rend(); ++it)
        if (auto r = fs_.MakeDirectory(*it); !r && r.Error().code != FsErrorCode::AlreadyExists) return;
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
