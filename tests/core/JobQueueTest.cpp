// Kiểm tra JobQueue với FakeFileSystem và QueueAppHost.
// Luồng test đóng vai UI thread: handler xung đột chạy khi PumpUntil bơm hàng đợi.

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

#include "JobQueue.h"

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"
#include "fakes/FakeLaneLock.h"
#include "fakes/QueueAppHost.h"

using namespace std::chrono_literals;

namespace {

struct JobFixture {
    JobFixture() {
        fs.AddDir("/src");
        fs.AddFile("/src/a.txt", 100);
        fs.AddDir("/src/sub");
        fs.AddFile("/src/sub/b.txt", 200);
        fs.AddDir("/dst");
        jobs = std::make_unique<JobQueue>(fs, host);
    }

    ~JobFixture() { jobs.reset(); }

    static JobRequest Request(JobType type, std::vector<const char*> sources, const char* target = "") {
        JobRequest r;
        r.type = type;
        for (const char* s : sources) r.sources.emplace_back(s);
        r.targetDir = Path(target);
        return r;
    }

    std::optional<JobProgress> Get(JobId id) const {
        for (auto& p : jobs->Snapshot())
            if (p.id == id) return p;
        return std::nullopt;
    }

    JobState State(JobId id) const {
        auto p = Get(id);
        return p ? p->state : JobState::Cancelled;
    }

    bool WaitFinished(JobId id) {
        return host.PumpUntil([&] { return IsFinished(State(id)); }, 5000ms);
    }

    bool WaitState(JobId id, JobState s) {
        return host.PumpUntil([&] { return State(id) == s; }, 5000ms);
    }

    bool WaitRunningWithProgress(JobId id) {
        return host.PumpUntil([&] {
            auto p = Get(id);
            return p && p->state == JobState::Running && p->bytesDone > 0;
        }, 5000ms);
    }

    // Handler trả lời lần lượt theo `answers`; ghi lại các yêu cầu.
    void AnswerWith(std::vector<ConflictDecision> answers) {
        replies = std::move(answers);
        jobs->SetConflictHandler([this](const ConflictRequest& r, ConflictReply reply) {
            asked.push_back(r);
            const size_t i = std::min(asked.size(), replies.size()) - 1;
            reply(replies[i]);
        });
    }

    FakeFileSystem                 fs;
    QueueAppHost                   host;
    std::unique_ptr<JobQueue>      jobs;
    std::vector<ConflictRequest>   asked;
    std::vector<ConflictDecision>  replies;
};

} // namespace

TEST(Job_CopyTree) {
    JobFixture f;
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));

    auto p = f.Get(id);
    REQUIRE(p.has_value());
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesTotal == 2);
    CHECK(p->filesDone == 2);
    CHECK(p->bytesTotal == 300);
    CHECK(p->bytesDone == 300);
    CHECK(f.fs.SizeOf("/dst/src/a.txt") == 100u);
    CHECK(f.fs.SizeOf("/dst/src/sub/b.txt") == 200u);
    CHECK(f.fs.Exists("/src/a.txt"));   // copy giữ nguồn
    CHECK(!f.jobs->HasActiveJobs());
}

TEST(Job_CopyIntoSameFolderMakesNumberedCopy) {
    JobFixture f;
    const JobId a = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/src"));
    REQUIRE(f.WaitFinished(a));
    CHECK(f.State(a) == JobState::Completed);
    CHECK(f.fs.SizeOf("/src/a (2).txt") == 100u);

    const JobId d = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src"}, "/"));
    REQUIRE(f.WaitFinished(d));
    CHECK(f.State(d) == JobState::Completed);
    CHECK(f.fs.SizeOf("/src (2)/sub/b.txt") == 200u);
}

TEST(Job_CopyIntoItselfFails) {
    JobFixture f;
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src"}, "/src/sub"));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Failed);
    REQUIRE(p->lastError.has_value());
    CHECK(p->lastError->code == FsErrorCode::InvalidName);
    CHECK(!f.fs.Exists("/src/sub/src"));
}

TEST(Job_CopyIntoSelfDifferentCaseFails) {
    JobFixture f;
    f.fs.SetCaseInsensitive(true);
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src"}, "/SRC/sub"));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Failed);
    REQUIRE(p->lastError.has_value());
    CHECK(p->lastError->code == FsErrorCode::InvalidName);
}

TEST(Job_ConflictWithoutHandlerFails) {
    JobFixture f;
    f.fs.AddFile("/dst/a.txt", 5);
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Failed);
    CHECK(p->filesFailed == 1);
    REQUIRE(p->lastError.has_value());
    CHECK(p->lastError->code == FsErrorCode::AlreadyExists);
    CHECK(f.fs.SizeOf("/dst/a.txt") == 5u);
}

TEST(Job_ConflictOverwriteRenameSkip) {
    {
        JobFixture f;
        f.fs.AddFile("/dst/a.txt", 5);
        f.AnswerWith({{ConflictAction::Overwrite, false}});
        const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
        REQUIRE(f.WaitFinished(id));
        CHECK(f.State(id) == JobState::Completed);
        REQUIRE(f.asked.size() == 1);
        CHECK(f.asked[0].IsNameConflict());
        CHECK(f.asked[0].source.Str() == "/src/a.txt");
        CHECK(f.asked[0].target.Str() == "/dst/a.txt");
        CHECK(f.fs.SizeOf("/dst/a.txt") == 100u);
    }
    {
        JobFixture f;
        f.fs.AddFile("/dst/a.txt", 5);
        f.AnswerWith({{ConflictAction::Rename, false}});
        const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
        REQUIRE(f.WaitFinished(id));
        CHECK(f.State(id) == JobState::Completed);
        CHECK(f.fs.SizeOf("/dst/a.txt") == 5u);
        CHECK(f.fs.SizeOf("/dst/a (2).txt") == 100u);
    }
    {
        JobFixture f;
        f.fs.AddFile("/dst/a.txt", 5);
        f.AnswerWith({{ConflictAction::Skip, false}});
        const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
        REQUIRE(f.WaitFinished(id));
        auto p = f.Get(id);
        CHECK(p->state == JobState::Completed);
        CHECK(p->filesSkipped == 1);
        CHECK(f.fs.SizeOf("/dst/a.txt") == 5u);
    }
}

TEST(Job_ConflictApplyToAll) {
    JobFixture f;
    f.fs.AddDir("/many");
    f.fs.AddDir("/out");
    for (const char* n : {"1", "2", "3"}) {
        f.fs.AddFile(Utf8("/many/") + n, 50);
        f.fs.AddFile(Utf8("/out/") + n, 1);
    }
    f.AnswerWith({{ConflictAction::Overwrite, true}});
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/many/1", "/many/2", "/many/3"}, "/out"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.asked.size() == 1);
    CHECK(f.fs.SizeOf("/out/1") == 50u);
    CHECK(f.fs.SizeOf("/out/3") == 50u);
}

TEST(Job_TransientErrorIsRetriedAutomatically) {
    JobFixture f;
    f.fs.FailOp("/src/a.txt", FsErrorCode::InUse, 2);
    f.AnswerWith({{ConflictAction::CancelJob, false}});   // không được hỏi
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.asked.empty());
    CHECK(f.fs.copyCalls == 3);
    CHECK(f.fs.SizeOf("/dst/a.txt") == 100u);
}

TEST(Job_PersistentErrorAsksRetryThenSkip) {
    JobFixture f;
    f.fs.FailOp("/src/a.txt", FsErrorCode::AccessDenied);
    f.AnswerWith({{ConflictAction::Retry, false}, {ConflictAction::Skip, false}});
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(f.asked.size() == 2);
    CHECK(!f.asked[0].IsNameConflict());
    CHECK(f.asked[0].error.code == FsErrorCode::AccessDenied);
    CHECK(p->filesSkipped == 1);
    CHECK(!f.fs.Exists("/dst/src/a.txt"));
    CHECK(f.fs.Exists("/dst/src/sub/b.txt"));
}

TEST(Job_MoveSameVolumeRenames) {
    JobFixture f;
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Move, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.fs.moveCalls == 1);
    CHECK(f.fs.copyCalls == 0);
    CHECK(f.fs.SizeOf("/dst/src/sub/b.txt") == 200u);
    CHECK(!f.fs.Exists("/src"));
}

TEST(Job_MoveAcrossVolumesCopiesThenDeletes) {
    JobFixture f;
    f.fs.SetVolume("/dst", "disk1", "vol1");
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Move, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.fs.copyCalls == 2);
    CHECK(f.fs.SizeOf("/dst/src/a.txt") == 100u);
    CHECK(f.fs.SizeOf("/dst/src/sub/b.txt") == 200u);
    CHECK(!f.fs.Exists("/src"));
}

// ----- Liên kết (symlink / junction): luôn là mục lá -----

namespace {

// /src/link: junction (thư mục có cờ Symlink); /src/link/inside.txt là nội dung nhìn qua liên kết.
// Enumerate("/src/link") lỗi → nếu Core đi vào trong, job sẽ có file lỗi.
void AddDirLink(JobFixture& f) {
    f.fs.AddDir("/src/link", EntryFlag_Symlink);
    f.fs.AddFile("/src/link/inside.txt", 50);
    f.fs.SetError("/src/link", FsErrorCode::AccessDenied);
}

bool AnyDeletedUnder(FakeFileSystem& fs, const Utf8& dir) {
    for (const Utf8& d : fs.Deleted())
        if (d.rfind(dir + "/", 0) == 0) return true;
    return false;
}

} // namespace

TEST(Job_CopyDoesNotDescendIntoDirLink) {
    JobFixture f;
    AddDirLink(f);
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesFailed == 0);
    CHECK(p->filesTotal == 3);   // a.txt, sub/b.txt, link
    CHECK(f.fs.CopiedLinks() == std::vector<Utf8>{"/src/link"});
    CHECK(f.fs.Exists("/dst/src/link"));
    CHECK(!f.fs.Exists("/dst/src/link/inside.txt"));
    CHECK(f.fs.SizeOf("/dst/src/sub/b.txt") == 200u);
}

TEST(Job_MoveAcrossVolumesKeepsLinkTarget) {
    JobFixture f;
    AddDirLink(f);
    f.fs.SetVolume("/dst", "disk1", "vol1");
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Move, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(!AnyDeletedUnder(f.fs, "/src/link"));   // không xoá gì XUYÊN QUA liên kết
    CHECK(f.fs.Exists("/dst/src/link"));
    CHECK(!f.fs.Exists("/src"));
}

TEST(Job_CopyTopLevelLink) {
    JobFixture f;
    AddDirLink(f);
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/link"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.fs.Exists("/dst/link"));
    CHECK(f.fs.copyCalls == 0);
}

TEST(Job_CopyFileSymlinkUsesCopyLink) {
    JobFixture f;
    f.fs.AddFile("/src/flink.txt", 10, 0, EntryFlag_Symlink);
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/flink.txt"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.fs.copyCalls == 0);
    CHECK(f.fs.CopiedLinks() == std::vector<Utf8>{"/src/flink.txt"});
}

TEST(Job_CopyLinkConflictOverwriteReplacesLink) {
    JobFixture f;
    AddDirLink(f);
    f.fs.AddFile("/dst/link", 7);
    f.AnswerWith({{ConflictAction::Overwrite, false}});
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/link"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    REQUIRE(f.asked.size() == 1);
    CHECK(f.asked[0].IsNameConflict());
    CHECK(!f.fs.SizeOf("/dst/link").has_value());   // giờ là liên kết (thư mục), không còn file cũ
    CHECK(f.fs.Exists("/dst/link"));
}

TEST(Job_CopyLinkUnsupportedSkipKeepsMoveSource) {
    JobFixture f;
    AddDirLink(f);
    f.fs.SetVolume("/dst", "disk1", "vol1");
    f.fs.FailOp("/src/link", FsErrorCode::NotSupported);
    f.AnswerWith({{ConflictAction::Skip, false}});
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Move, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesSkipped == 1);
    CHECK(f.fs.Exists("/src/link"));   // không chuyển được liên kết → giữ nguyên thư mục nguồn
    CHECK(!AnyDeletedUnder(f.fs, "/src/link"));
}

TEST(Job_MoveKeepsSourceWhenSomethingSkipped) {
    JobFixture f;
    f.fs.SetVolume("/dst", "disk1", "vol1");
    f.fs.AddDir("/dst/src");
    f.fs.AddFile("/dst/src/a.txt", 5);
    f.AnswerWith({{ConflictAction::Skip, false}});
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Move, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.fs.Exists("/src/a.txt"));            // bị bỏ qua → giữ lại ở nguồn
    CHECK(!f.fs.Exists("/src/sub/b.txt"));       // đã chuyển
    CHECK(f.fs.SizeOf("/dst/src/sub/b.txt") == 200u);
    CHECK(f.fs.SizeOf("/dst/src/a.txt") == 5u);
}

TEST(Job_TrashAndDelete) {
    JobFixture f;
    const JobId t = f.jobs->Submit(JobFixture::Request(JobType::Trash, {"/src/a.txt"}));
    REQUIRE(f.WaitFinished(t));
    CHECK(f.State(t) == JobState::Completed);
    CHECK(f.fs.Trashed() == std::vector<Utf8>{"/src/a.txt"});

    const JobId d = f.jobs->Submit(JobFixture::Request(JobType::Delete, {"/src/sub", "/missing"}));
    REQUIRE(f.WaitFinished(d));
    auto p = f.Get(d);
    CHECK(p->state == JobState::Failed);   // "/missing" không tồn tại
    CHECK(p->filesFailed == 1);
    CHECK(p->filesDone == 2);
    CHECK(!f.fs.Exists("/src/sub"));
}

namespace {
JobRequest ManyFiles(JobFixture& f, JobType type, const char* dir, int count) {
    f.fs.AddDir(dir);
    JobRequest r;
    r.type = type;
    for (int i = 0; i < count; ++i) {
        const Utf8 path = Utf8(dir) + "/f" + std::to_string(i);
        f.fs.AddFile(path, 1);
        r.sources.emplace_back(path);
    }
    return r;
}
} // namespace

TEST(Job_TrashManyItems) {
    JobFixture f;
    const JobId id = f.jobs->Submit(ManyFiles(f, JobType::Trash, "/many", 300));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesDone == 300);
    CHECK(f.fs.Trashed().size() == 300u);
}

TEST(Job_TrashNoRecycleBinAsksOnceThenDeletes) {
    JobFixture f;
    JobRequest r = ManyFiles(f, JobType::Trash, "/usb", 5);
    for (int i : {1, 2, 4}) f.fs.FailTrash("/usb/f" + std::to_string(i), FsErrorCode::NotSupported);
    f.AnswerWith({{ConflictAction::Overwrite, false}});   // = xoá vĩnh viễn
    const JobId id = f.jobs->Submit(std::move(r));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    REQUIRE(f.asked.size() == 1u);
    CHECK(f.asked[0].itemCount == 3u);
    CHECK(f.asked[0].error.code == FsErrorCode::NotSupported);
    CHECK(f.fs.Trashed().size() == 2u);
    for (int i = 0; i < 5; ++i) CHECK(!f.fs.Exists("/usb/f" + std::to_string(i)));
    CHECK(f.Get(id)->filesDone == 5);
}

TEST(Job_TrashNoRecycleBinSkipKeepsItems) {
    JobFixture f;
    JobRequest r = ManyFiles(f, JobType::Trash, "/usb", 4);
    for (int i : {0, 3}) f.fs.FailTrash("/usb/f" + std::to_string(i), FsErrorCode::NotSupported);
    f.AnswerWith({{ConflictAction::Skip, false}});
    const JobId id = f.jobs->Submit(std::move(r));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesSkipped == 2);
    CHECK(f.asked.size() == 1u);
    CHECK(f.fs.Exists("/usb/f0"));
    CHECK(f.fs.Exists("/usb/f3"));
    CHECK(!f.fs.Exists("/usb/f1"));
}

TEST(Job_TrashOtherErrorAsksPerItem) {
    JobFixture f;
    JobRequest r = ManyFiles(f, JobType::Trash, "/d", 3);
    f.fs.FailOp("/d/f1", FsErrorCode::AccessDenied);
    f.AnswerWith({{ConflictAction::Skip, false}});
    const JobId id = f.jobs->Submit(std::move(r));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    REQUIRE(f.asked.size() == 1u);
    CHECK(f.asked[0].itemCount == 1u);
    CHECK(f.asked[0].error.code == FsErrorCode::AccessDenied);
    CHECK(f.fs.Exists("/d/f1"));
    CHECK(f.fs.Trashed().size() == 2u);
}

TEST(Job_DeleteCountsEveryItem) {
    JobFixture f;
    f.fs.AddDir("/t");
    for (const char* d : {"/t/a", "/t/b"}) {
        f.fs.AddDir(d);
        for (int i = 0; i < 3; ++i) f.fs.AddFile(Utf8(d) + "/x" + std::to_string(i), 10);
    }
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Delete, {"/t"}));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesTotal == 9);   // /t, 2 thư mục, 6 file
    CHECK(p->filesDone == 9);
    CHECK(!f.fs.Exists("/t"));
}

TEST(Job_DeleteSkippedFileKeepsItsFolders) {
    JobFixture f;
    f.fs.AddDir("/t");
    f.fs.AddDir("/t/a");
    f.fs.AddFile("/t/a/locked", 1);
    f.fs.AddFile("/t/a/x", 1);
    f.fs.AddDir("/t/b");
    f.fs.AddFile("/t/b/y", 1);
    f.fs.FailOp("/t/a/locked", FsErrorCode::AccessDenied);
    f.AnswerWith({{ConflictAction::Skip, false}});
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Delete, {"/t"}));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesSkipped == 1);
    CHECK(p->filesFailed == 0);
    CHECK(f.fs.Exists("/t/a/locked"));
    CHECK(f.fs.Exists("/t/a"));
    CHECK(f.fs.Exists("/t"));
    CHECK(!f.fs.Exists("/t/a/x"));
    CHECK(!f.fs.Exists("/t/b"));
}

TEST(Job_CancelDuringCopy) {
    JobFixture f;
    f.fs.AddFile("/src/big", 1000);
    f.fs.SetCopySpeed(10, 3ms);
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big"}, "/dst"));
    REQUIRE(f.WaitRunningWithProgress(id));
    f.jobs->Cancel(id);
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Cancelled);
    CHECK(!f.fs.Exists("/dst/big"));
}

TEST(Job_PauseAndResume) {
    JobFixture f;
    f.fs.AddFile("/src/big", 1000);
    f.fs.SetCopySpeed(10, 3ms);
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big"}, "/dst"));
    REQUIRE(f.WaitRunningWithProgress(id));

    f.jobs->Pause(id);
    REQUIRE(f.WaitState(id, JobState::Paused));
    const uint64_t before = f.Get(id)->bytesDone;
    f.host.PumpFor(80ms);
    CHECK(f.Get(id)->bytesDone == before);
    CHECK(f.Get(id)->state == JobState::Paused);

    f.jobs->Resume(id);
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    CHECK(f.fs.SizeOf("/dst/big") == 1000u);
}

TEST(Job_SameDiskSequentialDifferentDiskParallel) {
    JobFixture f;
    f.fs.AddFile("/src/big1", 400);
    f.fs.AddFile("/src/big2", 400);
    f.fs.AddDir("/other");
    f.fs.SetVolume("/other", "disk1", "vol1");
    f.fs.SetCopySpeed(10, 3ms);

    const JobId j1 = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/dst"));
    const JobId j2 = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big2"}, "/dst"));
    const JobId j3 = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/other"));

    REQUIRE(f.WaitRunningWithProgress(j1));
    CHECK(f.State(j2) == JobState::Queued);              // cùng disk0 → chờ
    REQUIRE(f.WaitRunningWithProgress(j3));              // disk1 → chạy song song
    CHECK(!IsFinished(f.State(j1)));

    REQUIRE(f.WaitFinished(j1));
    REQUIRE(f.WaitFinished(j2));
    REQUIRE(f.WaitFinished(j3));
    CHECK(f.State(j2) == JobState::Completed);
    CHECK(f.fs.SizeOf("/other/big1") == 400u);
}

TEST(Job_RunNowBypassesLane) {
    JobFixture f;
    f.fs.AddFile("/src/big1", 400);
    f.fs.AddFile("/src/big2", 400);
    f.fs.SetCopySpeed(10, 3ms);
    const JobId j1 = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/dst"));
    const JobId j2 = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big2"}, "/dst"));
    REQUIRE(f.WaitRunningWithProgress(j1));
    CHECK(f.State(j2) == JobState::Queued);

    f.jobs->RunNow(j2);
    REQUIRE(f.WaitRunningWithProgress(j2));
    CHECK(!IsFinished(f.State(j1)));
    REQUIRE(f.WaitFinished(j1));
    REQUIRE(f.WaitFinished(j2));
    CHECK(f.fs.SizeOf("/dst/big2") == 400u);
}

TEST(Job_PausedQueuedJobDoesNotBlockLane) {
    JobFixture f;
    const JobId j1 = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
    f.jobs->Pause(j1);
    const JobId j2 = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/sub"}, "/dst"));
    REQUIRE(f.WaitFinished(j2));
    CHECK(f.State(j1) == JobState::Paused);
    CHECK(!f.fs.Exists("/dst/a.txt"));

    f.jobs->Resume(j1);
    REQUIRE(f.WaitFinished(j1));
    CHECK(f.fs.SizeOf("/dst/a.txt") == 100u);
}

TEST(Job_CancelWhileWaitingForUser) {
    JobFixture f;
    f.fs.AddFile("/dst/a.txt", 5);
    std::vector<ConflictReply> pendingReplies;
    f.jobs->SetConflictHandler([&](const ConflictRequest&, ConflictReply reply) {
        pendingReplies.push_back(std::move(reply));   // người dùng chưa trả lời
    });
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
    REQUIRE(f.WaitState(id, JobState::WaitingForUser));
    REQUIRE(f.host.PumpUntil([&] { return !pendingReplies.empty(); }));

    f.jobs->Cancel(id);
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Cancelled);
    pendingReplies[0]({ConflictAction::Overwrite, false});   // trả lời muộn: vô hại
    CHECK(f.fs.SizeOf("/dst/a.txt") == 5u);
}

TEST(Job_DestroyWithWorkInFlight) {
    QueueAppHost host;
    FakeFileSystem fs;
    fs.AddDir("/src");
    fs.AddDir("/dst");
    fs.AddFile("/src/big", 100000);
    fs.AddFile("/src/x", 1);
    fs.AddFile("/dst/x", 1);
    fs.SetCopySpeed(10, 3ms);
    {
        JobQueue jobs(fs, host);
        jobs.SetConflictHandler([](const ConflictRequest&, ConflictReply) {});   // không bao giờ trả lời
        jobs.Submit(JobFixture::Request(JobType::Copy, {"/src/big"}, "/dst"));
        JobRequest r = JobFixture::Request(JobType::Copy, {"/src/x"}, "/dst");
        const JobId waiting = jobs.Submit(r);
        jobs.RunNow(waiting);
        host.PumpFor(100ms);
        // Huỷ khi một job đang copy và một job đang chờ người dùng.
    }
    host.PumpFor(50ms);
    CHECK(!fs.Exists("/dst/big"));
}

TEST(Job_ClearFinished) {
    JobFixture f;
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.jobs->Snapshot().size() == 1);
    f.jobs->ClearFinished();
    CHECK(f.jobs->Snapshot().empty());
}

// ----- Khoá lane liên tiến trình (QĐ-5 giữa các cửa sổ) -----

namespace {

// Hai JobQueue dùng chung một FakeLaneLock = hai cửa sổ (tiến trình) ghi vào cùng máy.
struct TwoQueues {
    TwoQueues() {
        fs.AddDir("/src");
        fs.AddFile("/src/big1", 400);
        fs.AddFile("/src/big2", 400);
        fs.AddDir("/dst");
        fs.AddDir("/other");
        fs.SetVolume("/other", "disk1", "vol1");
        // 40 chunk × 15ms ≈ 600ms mỗi job, trên mọi OS: các test dưới cần job A còn chạy sau ~150ms.
        // (3ms chỉ đủ chậm trên Windows, nơi sleep_for làm tròn lên ~15,6ms; Linux / macOS ngủ đúng 3ms
        // nên job xong trong ~120ms.)
        fs.SetCopySpeed(10, 15ms);
        a = std::make_unique<JobQueue>(fs, host, &lanes);
        b = std::make_unique<JobQueue>(fs, host, &lanes);
    }
    ~TwoQueues() {
        a.reset();
        b.reset();
    }
    static JobState StateOf(JobQueue& q, JobId id) {
        for (auto& p : q.Snapshot())
            if (p.id == id) return p.state;
        return JobState::Cancelled;
    }
    // Bơm tới khi cả hai job xong; ghi lại có lúc nào cả hai cùng Running không.
    bool RunBoth(JobId ja, JobId jb, bool& overlapped) {
        overlapped = false;
        return host.PumpUntil([&] {
            const JobState sa = StateOf(*a, ja), sb = StateOf(*b, jb);
            if (sa == JobState::Running && sb == JobState::Running) overlapped = true;
            return IsFinished(sa) && IsFinished(sb);
        }, 10000ms);
    }

    FakeFileSystem            fs;
    QueueAppHost              host;
    FakeLaneLock              lanes;
    std::unique_ptr<JobQueue> a, b;
};

} // namespace

TEST(Job_LaneLockSerializesAcrossQueues) {
    TwoQueues t;
    const JobId ja = t.a->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/dst"));
    const JobId jb = t.b->Submit(JobFixture::Request(JobType::Copy, {"/src/big2"}, "/dst"));
    bool overlapped = false;
    REQUIRE(t.RunBoth(ja, jb, overlapped));
    CHECK(!overlapped);   // cùng disk0 → một job một lúc, dù ở hai "cửa sổ"
    CHECK(TwoQueues::StateOf(*t.a, ja) == JobState::Completed);
    CHECK(TwoQueues::StateOf(*t.b, jb) == JobState::Completed);
}

TEST(Job_LaneLockDifferentDisksRunInParallel) {
    TwoQueues t;
    const JobId ja = t.a->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/dst"));
    const JobId jb = t.b->Submit(JobFixture::Request(JobType::Copy, {"/src/big2"}, "/other"));
    bool overlapped = false;
    REQUIRE(t.RunBoth(ja, jb, overlapped));
    CHECK(overlapped);
}

TEST(Job_CancelWhileWaitingForLaneLock) {
    TwoQueues t;
    const JobId ja = t.a->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/dst"));
    REQUIRE(t.host.PumpUntil([&] { return TwoQueues::StateOf(*t.a, ja) == JobState::Running; }));
    const JobId jb = t.b->Submit(JobFixture::Request(JobType::Copy, {"/src/big2"}, "/dst"));
    t.host.PumpFor(150ms);
    CHECK(TwoQueues::StateOf(*t.b, jb) == JobState::Queued);   // đang chờ lane của "cửa sổ" kia
    t.b->Cancel(jb);
    REQUIRE(t.host.PumpUntil([&] { return IsFinished(TwoQueues::StateOf(*t.b, jb)); }));
    CHECK(TwoQueues::StateOf(*t.b, jb) == JobState::Cancelled);
    CHECK(!t.fs.Exists("/dst/big2"));
    CHECK(!IsFinished(TwoQueues::StateOf(*t.a, ja)));
}

TEST(Job_RunNowBypassesLaneLock) {
    TwoQueues t;
    const JobId ja = t.a->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/dst"));
    REQUIRE(t.host.PumpUntil([&] { return TwoQueues::StateOf(*t.a, ja) == JobState::Running; }));
    const JobId jb = t.b->Submit(JobFixture::Request(JobType::Copy, {"/src/big2"}, "/dst"));
    t.host.PumpFor(150ms);
    t.b->RunNow(jb);
    bool overlapped = false;
    REQUIRE(t.RunBoth(ja, jb, overlapped));
    CHECK(overlapped);
    CHECK(t.fs.SizeOf("/dst/big2") == 400u);
}

// ----- Cây quét nén, thu hồi luồng -----

TEST(Job_DeepTreeCopy) {
    JobFixture f;
    Utf8 dir = "/deep";
    f.fs.AddDir(dir);
    for (int level = 0; level < 10; ++level) {
        for (int k = 0; k < 3; ++k) f.fs.AddFile(dir + "/f" + std::to_string(k) + ".txt", 1 + level);
        f.fs.AddDir(dir + "/side" + std::to_string(level));
        f.fs.AddFile(dir + "/side" + std::to_string(level) + "/s.txt", 2);
        dir += "/d" + std::to_string(level);
        f.fs.AddDir(dir);
    }
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/deep"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    auto p = f.Get(id);
    CHECK(p->state == JobState::Completed);
    CHECK(p->filesTotal == 40);   // 10 cấp × (3 file + 1 file trong side)
    CHECK(f.fs.SizeOf("/dst/deep/d0/d1/d2/d3/d4/d5/d6/d7/d8/f2.txt") == 10u);
    CHECK(f.fs.SizeOf("/dst/deep/d0/d1/side2/s.txt") == 2u);
    CHECK(f.fs.Exists("/dst/deep/d0/d1/d2/d3/d4/d5/d6/d7/d8/d9"));
}

TEST(Job_SkippedDirSkipsDescendantsOnly) {
    JobFixture f;
    f.fs.AddDir("/src/a");
    f.fs.AddFile("/src/a/x.txt", 1);
    f.fs.AddDir("/src/ab");   // cùng tiền tố tên với "a" — không được bỏ qua nhầm
    f.fs.AddFile("/src/ab/y.txt", 1);
    f.fs.FailOp("/dst/src/a", FsErrorCode::AccessDenied);   // MakeDirectory của đích /dst/src/a lỗi
    f.AnswerWith({{ConflictAction::Skip, false}});
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src"}, "/dst"));
    REQUIRE(f.WaitFinished(id));
    CHECK(!f.fs.Exists("/dst/src/a/x.txt"));
    CHECK(f.fs.SizeOf("/dst/src/ab/y.txt") == 1u);
    CHECK(f.fs.SizeOf("/dst/src/sub/b.txt") == 200u);
    auto p = f.Get(id);
    CHECK(p->filesSkipped == 1);
}

TEST(Job_DeleteTreeStillChildrenFirst) {
    JobFixture f;
    const JobId id = f.jobs->Submit(JobFixture::Request(JobType::Delete, {"/src"}));
    REQUIRE(f.WaitFinished(id));
    CHECK(f.State(id) == JobState::Completed);
    const auto d = f.fs.Deleted();
    REQUIRE(!d.empty());
    CHECK(d.back() == "/src");   // thư mục gốc xoá sau cùng
    CHECK(!f.fs.Exists("/src"));
}

TEST(Job_IdleLaneExitsAndRestarts) {
    FakeFileSystem fs;
    fs.AddDir("/src");
    fs.AddFile("/src/a.txt", 10);
    fs.AddDir("/dst");
    QueueAppHost host;
    JobQueue jobs(fs, host, nullptr, 50ms);
    auto finished = [&](JobId id) {
        return host.PumpUntil([&] {
            for (auto& p : jobs.Snapshot())
                if (p.id == id) return IsFinished(p.state);
            return false;
        });
    };
    const JobId j1 = jobs.Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/dst"));
    REQUIRE(finished(j1));
    REQUIRE(host.PumpUntil([&] { jobs.ClearFinished(); return jobs.WorkerThreadCount() == 0; }, 2000ms));
    const JobId j2 = jobs.Submit(JobFixture::Request(JobType::Copy, {"/src/a.txt"}, "/src"));   // tạo lane mới
    REQUIRE(finished(j2));
    CHECK(fs.SizeOf("/src/a (2).txt") == 10u);
}

TEST(Job_RunNowThreadsAreReaped) {
    JobFixture f;
    f.fs.AddFile("/src/big1", 50);
    f.fs.SetCopySpeed(10, 2ms);
    const JobId j = f.jobs->Submit(JobFixture::Request(JobType::Copy, {"/src/big1"}, "/dst"));
    f.jobs->RunNow(j);
    REQUIRE(f.WaitFinished(j));
    const size_t before = f.jobs->WorkerThreadCount();
    REQUIRE(f.host.PumpUntil([&] { f.jobs->ClearFinished(); return f.jobs->WorkerThreadCount() < before || before <= 1; }));
    f.jobs->ClearFinished();
    CHECK(f.jobs->WorkerThreadCount() <= 1);   // còn tối đa lane (nếu job được định tuyến trước RunNow)
}
