#pragma once
// Hàng đợi thao tác file nền (copy/move/trash/delete, và rename/restore khi hoàn tác).
// Xem docs/ARCHITECTURE.md §9 (QĐ-5).
//
// - Mỗi ổ VẬT LÝ đích (VolumeInfo::physicalId) có một lane chạy tuần tự từng job.
//   Job ghi vào các ổ khác nhau chạy song song. RunNow() cho một job chạy ngay ngoài lane.
// - Mỗi job có JobId và CancellationSource riêng.
// - Thao tác OS đi qua IFileSystem; file này không chứa API hệ điều hành.
//
// LUỒNG: mọi hàm public an toàn khi gọi từ mọi luồng (thường là UI thread) và không chặn I/O.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "model/FsError.h"
#include "model/Path.h"

class IFileSystem;
class IAppHost;
class ILaneLock;

using JobId = uint64_t;

// Rename: đổi tên sources[i] thành targets[i] (cùng thư mục). Restore: đưa sources[i] (chỗ trong Thùng rác, xem
// JobResult của job Trash) về targets[i]. Cả hai dùng cho hoàn tác (AppController::Undo).
enum class JobType : uint8_t { Copy, Move, Trash, Delete, Rename, Restore };

enum class JobState : uint8_t {
    Queued,
    Scanning,        // đang duyệt cây thư mục, đếm tổng số file / dung lượng
    Running,
    WaitingForUser,  // chờ quyết định xung đột hoặc lỗi
    Paused,
    Completed,       // xong; có thể có file bị người dùng chọn bỏ qua (filesSkipped)
    Failed,          // xong nhưng có file lỗi (filesFailed > 0); xem lastError
    Cancelled,
};

inline bool IsFinished(JobState s) noexcept {
    return s == JobState::Completed || s == JobState::Failed || s == JobState::Cancelled;
}

struct JobRequest {
    JobType           type = JobType::Copy;
    std::vector<Path> sources;
    Path              targetDir;   // bỏ trống với Trash/Delete
    // Không rỗng: đích đầy đủ của từng nguồn (cùng số phần tử với sources), thay cho targetDir / tên nguồn; thư mục
    // cha còn thiếu được tạo lại. Bắt buộc với Rename / Restore; Copy / Move dùng khi hoàn tác (mỗi mục về chỗ cũ).
    std::vector<Path> targets;
};

// Một mục gốc (sources[i]) đã xong trọn vẹn: trước ở `from`, nay ở `to` — Copy / Move / Rename / Restore: chỗ mới
// (kể cả tên "(2)" khi chọn Keep both); Trash: chỗ trong Thùng rác (chỉ khi platform báo được). Mục bị bỏ qua, lỗi
// một phần, hay thư mục được gộp vào thư mục đã có không có ở đây. Delete: luôn rỗng.
struct JobItemDone {
    Path from;
    Path to;
};

struct JobResult {
    JobId                    id = 0;
    JobType                  type = JobType::Copy;
    JobState                 state = JobState::Completed;
    std::vector<JobItemDone> items;
};

// Chạy trên UI thread khi job kết thúc (kể cả bị huỷ).
using FinishedHandler = std::function<void(const JobResult&)>;

// Với xung đột tên (error.code == AlreadyExists): UI cho chọn Overwrite / Rename / Skip / CancelJob.
// Với lỗi khác (AccessDenied, InUse, DiskFull...):  UI cho chọn Retry / Skip / CancelJob.
// Job Trash, error.code == NotSupported (ổ không có Thùng rác, tên Thùng rác không nhận): hỏi MỘT lần cho cả
// itemCount mục; Overwrite = xoá vĩnh viễn các mục đó, Skip = giữ nguyên, CancelJob = huỷ job.
enum class ConflictAction : uint8_t { Overwrite, Rename, Skip, Retry, CancelJob };

struct ConflictRequest {
    JobId   job = 0;
    Path    source;
    Path    target;
    FsError error;
    size_t  itemCount = 1;   // > 1: một câu hỏi cho nhiều mục cùng lỗi (source là mục đầu tiên)

    bool IsNameConflict() const noexcept { return error.code == FsErrorCode::AlreadyExists; }
};

struct ConflictDecision {
    ConflictAction action = ConflictAction::Skip;
    bool           applyToAll = false;   // áp dụng cho các trường hợp cùng loại còn lại trong job
};

// Gọi được từ mọi luồng, một lần cho mỗi ConflictRequest (các lần sau bị bỏ qua).
using ConflictReply = std::function<void(ConflictDecision)>;

// Chạy trên UI thread. UI hiện hộp thoại rồi gọi reply.
// Nếu không đặt handler: xung đột và lỗi đều được tính là file lỗi (job kết thúc Failed).
using ConflictHandler = std::function<void(const ConflictRequest&, ConflictReply)>;

struct JobProgress {
    JobId    id = 0;
    JobType  type = JobType::Copy;
    JobState state = JobState::Queued;
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
    uint64_t filesDone = 0;      // gồm cả file bị bỏ qua / lỗi
    uint64_t filesTotal = 0;
    uint64_t filesSkipped = 0;
    uint64_t filesFailed = 0;
    double   bytesPerSecond = 0.0;   // trung bình trượt ~3 giây
    Utf8     currentFile;
    std::optional<FsError> lastError;
};

class JobQueue {
public:
    // laneLock: khoá lane liên tiến trình (QĐ-5 giữa các cửa sổ); nullptr = chỉ tuần tự trong tiến trình này.
    // laneIdle: lane không có việc quá lâu thì luồng của nó tự thoát (tạo lại khi có job mới).
    JobQueue(IFileSystem& fs, IAppHost& host, ILaneLock* laneLock = nullptr,
             std::chrono::milliseconds laneIdle = std::chrono::seconds(30));
    ~JobQueue();   // huỷ mọi job và join các worker

    JobQueue(const JobQueue&) = delete;
    JobQueue& operator=(const JobQueue&) = delete;

    void  SetConflictHandler(ConflictHandler handler);
    void  SetFinishedHandler(FinishedHandler handler);
    JobId Submit(JobRequest request);
    void  Pause(JobId id);
    void  Resume(JobId id);
    void  Cancel(JobId id);
    void  CancelAll();
    void  RunNow(JobId id);    // bỏ qua hàng đợi của lane, chạy song song ngay
    void  ClearFinished();     // xoá các job đã kết thúc khỏi danh sách

    // UI đọc theo nhịp frame; không có sự kiện cho mỗi chunk.
    std::vector<JobProgress> Snapshot() const;
    bool HasActiveJobs() const;

    // Số luồng worker còn sống chưa được thu hồi (lane + RunNow). Để chẩn đoán / kiểm thử.
    size_t WorkerThreadCount() const;

private:
    struct Job;
    struct Lane;
    struct ScanNode;
    struct ScanTree;
    enum class Outcome : uint8_t { Done, Skipped, Failed, Cancelled };
    using Operation = std::function<Result<void>(const Path& target, bool overwrite)>;

    // Luồng
    void RouterLoop();
    void LaneLoop(Lane& lane);
    std::optional<JobId> PeekRunnable(Lane& lane);   // job kế tiếp chạy được (không lấy ra); giữ mutex_
    void StartDetached(Job& job);                   // gọi khi đang giữ mutex_
    void ReapThreads();                             // join luồng RunNow đã xong và lane đã tự thoát

    // Thực thi
    void RunJob(Job& job);
    void RunCopyOrMove(Job& job);
    void RunTrash(Job& job);
    void RunDelete(Job& job);
    void RunRenameOrRestore(Job& job);
    void ReportFinished(Job& job);
    void EnsureParent(const Path& path);   // tạo các thư mục cha còn thiếu (hoàn tác về chỗ cũ đã bị xoá)
    bool Scan(Job& job, const std::vector<size_t>& tops, ScanTree& tree, std::vector<bool>& topClean);
    void ExecuteItems(Job& job, const ScanTree& tree, std::vector<bool>& topClean, bool deleteSourceAfterCopy);
    Outcome Attempt(Job& job, const Path& source, Path& target, bool isNameConflictPossible,
                    const Operation& op);
    std::optional<ConflictDecision> Decide(Job& job, const ConflictRequest& request);

    // Tiện ích
    void OnFileProgress(Job& job, uint64_t bytesInCurrentFile);
    void WaitIfPaused(Job& job);
    bool SleepCancellable(Job& job, std::chrono::milliseconds duration);
    void SetState(Job& job, JobState state);
    void SetCurrentFile(Job& job, const Path& path);
    void RecordError(Job& job, const FsError& error);
    std::optional<Path> UniqueName(const Path& wanted);
    Utf8 ResolveLaneKey(const JobRequest& request);

    IFileSystem& fs_;
    IAppHost&    host_;
    ILaneLock*   laneLock_ = nullptr;
    std::chrono::milliseconds laneIdle_;

    mutable std::mutex      mutex_;
    std::condition_variable wakeCv_;   // router, lane, pause/resume
    std::atomic<bool>       stopping_{false};

    ConflictHandler                                         conflictHandler_;
    FinishedHandler                                         finishedHandler_;
    JobId                                                   nextId_ = 1;
    std::map<JobId, std::unique_ptr<Job>>                   jobs_;
    std::deque<JobId>                                       routerQueue_;
    std::unordered_map<std::string, std::unique_ptr<Lane>> lanes_;   // key: VolumeInfo::physicalId
    std::map<std::thread::id, std::thread>                  detached_;  // job chạy bằng RunNow
    std::vector<std::thread::id>                            detachedDone_;   // RunNow đã xong, chờ join
    std::vector<std::thread>                                retiredLanes_;   // lane rảnh đã tự thoát, chờ join
    std::thread                                             routerThread_;

    std::shared_ptr<int> alive_ = std::make_shared<int>(0);   // chặn task UI sau khi bị huỷ
};
