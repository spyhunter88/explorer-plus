// Hoàn tác (Ctrl+Z): UndoHistory, AppController::Undo và các job Rename / Restore / Move có đích riêng của JobQueue.
// Luồng test đóng vai UI thread (QueueAppHost::PumpUntil).

#include <chrono>
#include <optional>
#include <set>
#include <string>

#include "AppController.h"
#include "UndoHistory.h"

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"
#include "fakes/FakeWatcher.h"
#include "fakes/QueueAppHost.h"

using namespace std::chrono_literals;

namespace {

struct UndoFixture {
    UndoFixture() {
        fs.AddDir("/w");
        fs.AddFile("/w/a.txt", 10);
        fs.AddDir("/w/sub");
        fs.AddFile("/w/sub/inner.txt", 5);
        fs.AddDir("/dst");
        AppControllerOptions o;
        o.vfs.debounce = 5ms;
        app = std::make_unique<AppController>(fs, watcher, host, nullptr, o);
        app->SetUndoSubmittedHandler([this](JobId id, const JobRequest& r) {
            lastUndoJob = id;
            lastUndoRequest = r;
        });
        tab = app->Tabs().NewTab(PaneSide::Left, Path("/w"));
        host.PumpUntil([&] { return app->Tabs().FindTab(tab)->loadState != LoadState::Loading; });
    }
    ~UndoFixture() { app.reset(); }

    bool WaitJob(JobId id) {
        return host.PumpUntil([&] {
            for (auto& p : app->Jobs()->Snapshot())
                if (p.id == id) return IsFinished(p.state);
            return false;
        });
    }
    // Job xong VÀ FinishedHandler đã chạy (lịch sử đã ghi).
    bool WaitRecorded(JobId id, size_t count) {
        return WaitJob(id) && host.PumpUntil([&] { return app->UndoCount() == count; });
    }
    // Bấm Ctrl+Z rồi chờ job hoàn tác chạy xong.
    bool UndoAndWait() {
        lastUndoJob = 0;
        if (!app->Undo(tab)) return false;
        return host.PumpUntil([&] { return lastUndoJob != 0; }) && WaitJob(lastUndoJob);
    }
    std::set<std::string> Selected() const {
        std::set<std::string> out;
        const TabState& t = *app->Tabs().FindTab(tab);
        for (uint32_t e : t.selection.entries) out.emplace(t.view.snapshot->Name(t.view.snapshot->entries[e]));
        return out;
    }

    FakeFileSystem                 fs;
    FakeWatcher                    watcher;
    QueueAppHost                   host;
    std::unique_ptr<AppController> app;
    TabId                          tab = 0;
    JobId                          lastUndoJob = 0;
    JobRequest                     lastUndoRequest;
};

UndoEntry EntryNamed(const std::string& name) {
    return UndoEntry{UndoKind::Rename, {JobItemDone{Path("/x/" + name), Path("/x/" + name + "2")}}};
}

} // namespace

TEST(Undo_HistoryKeepsTheLast32) {
    UndoHistory h;
    CHECK(h.Limit() == 32u);   // như File Explorer (Windows Vista trở đi)
    h.Push(UndoEntry{UndoKind::Move, {}});   // không có mục nào: bỏ qua
    CHECK(h.Size() == 0u);
    for (int i = 0; i < 40; ++i) h.Push(EntryNamed(std::to_string(i)));
    CHECK(h.Size() == 32u);
    REQUIRE(h.Peek() != nullptr);
    CHECK(h.Peek()->items[0].from.Str() == "/x/39");
    for (int i = 39; i >= 8; --i) {
        auto e = h.Pop();
        REQUIRE(e.has_value());
        CHECK(e->items[0].from.Str() == "/x/" + std::to_string(i));
    }
    CHECK(!h.Pop().has_value());   // 0..7 đã bị bỏ khi đầy
}

TEST(Undo_MoveGoesBackToEachOriginalFolder) {
    UndoFixture f;
    // Hai nguồn ở hai thư mục khác nhau (ví dụ chọn từ kết quả tìm kiếm).
    const JobId id = f.app->CopyOrMove({Path("/w/a.txt"), Path("/w/sub/inner.txt")}, Path("/dst"), true);
    REQUIRE(f.WaitRecorded(id, 1));
    CHECK(f.fs.Exists("/dst/a.txt"));
    CHECK(f.fs.Exists("/dst/inner.txt"));
    CHECK(f.app->NextUndo()->kind == UndoKind::Move);

    REQUIRE(f.UndoAndWait());
    CHECK(f.lastUndoRequest.type == JobType::Move);
    CHECK(f.fs.Exists("/w/a.txt"));
    CHECK(f.fs.Exists("/w/sub/inner.txt"));
    CHECK(!f.fs.Exists("/dst/a.txt"));
    CHECK(!f.fs.Exists("/dst/inner.txt"));
    CHECK(f.app->UndoCount() == 0u);   // hoàn tác không tự ghi thêm vào lịch sử
    CHECK(!f.app->Undo(f.tab));         // lịch sử trống
}

TEST(Undo_MoveAcrossDrivesCopiesBack) {
    UndoFixture f;
    f.fs.SetVolume("/dst", "disk1", "vol1");   // khác ổ: copy + xoá, cả lúc đi lẫn lúc về
    const JobId id = f.app->CopyOrMove({Path("/w/sub")}, Path("/dst"), true);
    REQUIRE(f.WaitRecorded(id, 1));
    CHECK(f.fs.Exists("/dst/sub/inner.txt"));
    CHECK(!f.fs.Exists("/w/sub"));

    REQUIRE(f.UndoAndWait());
    CHECK(f.fs.SizeOf("/w/sub/inner.txt") == 5u);
    CHECK(!f.fs.Exists("/dst/sub"));
}

TEST(Undo_MoveWithKeepBothRestoresTheOriginalName) {
    UndoFixture f;
    f.fs.AddFile("/dst/a.txt", 99);
    f.app->Jobs()->SetConflictHandler([](const ConflictRequest&, ConflictReply reply) {
        reply(ConflictDecision{ConflictAction::Rename, false});
    });
    const JobId id = f.app->CopyOrMove({Path("/w/a.txt")}, Path("/dst"), true);
    REQUIRE(f.WaitRecorded(id, 1));
    CHECK(f.fs.SizeOf("/dst/a (2).txt") == 10u);

    REQUIRE(f.UndoAndWait());
    CHECK(f.fs.SizeOf("/w/a.txt") == 10u);
    CHECK(!f.fs.Exists("/dst/a (2).txt"));
    CHECK(f.fs.SizeOf("/dst/a.txt") == 99u);   // mục vốn có ở đích không bị đụng tới
}

TEST(Undo_MergedFolderIsNotRecorded) {
    UndoFixture f;
    f.fs.AddDir("/dst/sub");   // gộp vào thư mục đã có: hoàn tác sẽ kéo theo cả nội dung vốn có → không ghi
    f.fs.AddFile("/dst/sub/old.txt", 1);
    f.app->Jobs()->SetConflictHandler([](const ConflictRequest&, ConflictReply reply) {
        reply(ConflictDecision{ConflictAction::Overwrite, true});
    });
    const JobId id = f.app->CopyOrMove({Path("/w/sub")}, Path("/dst"), true);
    REQUIRE(f.WaitJob(id));
    f.host.PumpFor(30ms);
    CHECK(f.fs.Exists("/dst/sub/inner.txt"));
    CHECK(f.app->UndoCount() == 0u);
}

TEST(Undo_RenameBack) {
    UndoFixture f;
    std::optional<bool> ok;
    f.app->Rename(f.tab, Path("/w/a.txt"), "b.txt", [&](const Result<void>& r) { ok = r.HasValue(); });
    REQUIRE(f.host.PumpUntil([&] { return ok.has_value(); }));
    REQUIRE(*ok);
    CHECK(f.app->UndoCount() == 1u);
    CHECK(f.app->NextUndo()->kind == UndoKind::Rename);

    REQUIRE(f.UndoAndWait());
    CHECK(f.lastUndoRequest.type == JobType::Rename);
    CHECK(f.fs.Exists("/w/a.txt"));
    CHECK(!f.fs.Exists("/w/b.txt"));
}

TEST(Undo_RenameJobWithManyItemsAndConflict) {
    FakeFileSystem fs;
    QueueAppHost host;
    fs.AddDir("/r");
    for (int i = 0; i < 20; ++i) fs.AddFile("/r/new" + std::to_string(i), 1);
    fs.AddFile("/r/old3", 7);   // tên cũ đã bị chiếm → hỏi trùng tên
    JobQueue q(fs, host);
    std::vector<ConflictRequest> asked;
    q.SetConflictHandler([&](const ConflictRequest& r, ConflictReply reply) {
        asked.push_back(r);
        reply(ConflictDecision{ConflictAction::Rename, false});
    });
    std::optional<JobResult> done;
    q.SetFinishedHandler([&](const JobResult& r) { done = r; });
    JobRequest r;
    r.type = JobType::Rename;
    for (int i = 0; i < 20; ++i) {
        r.sources.push_back(Path("/r/new" + std::to_string(i)));
        r.targets.push_back(Path("/r/old" + std::to_string(i)));
    }
    const JobId id = q.Submit(r);
    REQUIRE(host.PumpUntil([&] { return done.has_value(); }));
    CHECK(done->id == id);
    CHECK(done->state == JobState::Completed);
    CHECK(done->items.size() == 20u);
    REQUIRE(asked.size() == 1u);
    CHECK(asked[0].IsNameConflict());
    CHECK(fs.Exists("/r/old0"));
    CHECK(fs.Exists("/r/old19"));
    CHECK(fs.SizeOf("/r/old3") == 7u);
    CHECK(fs.SizeOf("/r/old3 (2)") == 1u);
    CHECK(!fs.Exists("/r/new0"));
    auto snap = q.Snapshot();
    REQUIRE(snap.size() == 1u);
    CHECK(snap[0].type == JobType::Rename);
    CHECK(snap[0].filesTotal == 20u);
    CHECK(snap[0].filesDone == 20u);
}

TEST(Undo_JobWithMismatchedTargetsFails) {
    FakeFileSystem fs;
    QueueAppHost host;
    fs.AddFile("/a", 1);
    JobQueue q(fs, host);
    std::optional<JobResult> done;
    q.SetFinishedHandler([&](const JobResult& r) { done = r; });
    JobRequest r;
    r.type = JobType::Restore;   // thiếu targets
    r.sources = {Path("/a")};
    q.Submit(r);
    REQUIRE(host.PumpUntil([&] { return done.has_value(); }));
    CHECK(done->state == JobState::Failed);
    CHECK(done->items.empty());
    CHECK(fs.Exists("/a"));
}

TEST(Undo_TrashRestoresAndSelects) {
    UndoFixture f;
    const JobId id = f.app->Remove({Path("/w/a.txt"), Path("/w/sub")}, false);
    REQUIRE(f.WaitRecorded(id, 1));
    CHECK(!f.fs.Exists("/w/a.txt"));
    CHECK(!f.fs.Exists("/w/sub/inner.txt"));
    CHECK(f.app->NextUndo()->kind == UndoKind::Trash);

    REQUIRE(f.UndoAndWait());
    CHECK(f.lastUndoRequest.type == JobType::Restore);
    CHECK(f.fs.SizeOf("/w/a.txt") == 10u);
    CHECK(f.fs.SizeOf("/w/sub/inner.txt") == 5u);
    CHECK(f.fs.restoreCalls == 2);

    // Mục vừa khôi phục được chọn khi chúng hiện ra trong tab.
    f.watcher.Fire(Path("/w"), ChangeBatch{});
    CHECK(f.host.PumpUntil([&] {
        f.app->ApplyPendingSelections();
        return f.Selected() == std::set<std::string>{"a.txt", "sub"};
    }));
}

TEST(Undo_TrashWithoutKnownLocationOrPermanentDeleteIsNotRecorded) {
    UndoFixture f;
    f.fs.SetReportTrashLocation(false);
    const JobId t = f.app->Remove({Path("/w/a.txt")}, false);
    REQUIRE(f.WaitJob(t));
    const JobId d = f.app->Remove({Path("/w/sub")}, true);
    REQUIRE(f.WaitJob(d));
    f.fs.AddFile("/w/c.txt", 1);
    const JobId c = f.app->CopyOrMove({Path("/w/c.txt")}, Path("/dst"), false);   // copy: không ghi
    REQUIRE(f.WaitJob(c));
    f.host.PumpFor(30ms);
    CHECK(f.app->UndoCount() == 0u);
}

TEST(Undo_RestoreAsksOnConflictAndRecreatesMissingFolder) {
    UndoFixture f;
    std::vector<ConflictRequest> asked;
    f.app->Jobs()->SetConflictHandler([&](const ConflictRequest& r, ConflictReply reply) {
        asked.push_back(r);
        reply(ConflictDecision{ConflictAction::Rename, false});
    });
    const JobId t1 = f.app->Remove({Path("/w/sub/inner.txt")}, false);
    REQUIRE(f.WaitRecorded(t1, 1));
    const JobId t2 = f.app->Remove({Path("/w/a.txt")}, false);
    REQUIRE(f.WaitRecorded(t2, 2));
    f.fs.AddFile("/w/a.txt", 3);   // chỗ cũ đã có file mới cùng tên
    const JobId d = f.app->Remove({Path("/w/sub")}, true);   // thư mục chứa inner.txt bị xoá hẳn
    REQUIRE(f.WaitJob(d));

    REQUIRE(f.UndoAndWait());   // a.txt
    REQUIRE(asked.size() == 1u);
    CHECK(asked[0].IsNameConflict());
    CHECK(asked[0].target.Str() == "/w/a.txt");
    CHECK(f.fs.SizeOf("/w/a.txt") == 3u);
    CHECK(f.fs.SizeOf("/w/a (2).txt") == 10u);

    REQUIRE(f.UndoAndWait());   // inner.txt: /w/sub được tạo lại
    CHECK(f.fs.SizeOf("/w/sub/inner.txt") == 5u);
}

TEST(Undo_RestoreAfterTrashWasEmptiedReportsError) {
    UndoFixture f;
    std::vector<ConflictRequest> asked;
    f.app->Jobs()->SetConflictHandler([&](const ConflictRequest& r, ConflictReply reply) {
        asked.push_back(r);
        reply(ConflictDecision{ConflictAction::Skip, false});
    });
    const JobId t = f.app->Remove({Path("/w/a.txt")}, false);
    REQUIRE(f.WaitRecorded(t, 1));
    f.fs.EmptyTrash();
    REQUIRE(f.UndoAndWait());
    REQUIRE(asked.size() == 1u);
    CHECK(asked[0].error.code == FsErrorCode::NotFound);
    CHECK(!f.fs.Exists("/w/a.txt"));
}

TEST(Undo_RepeatedUndoRunsInOrder) {
    UndoFixture f;
    f.fs.SetVolume("/dst", "disk1", "vol1");   // hai ổ khác nhau: hai lane có thể chạy song song
    f.fs.SetCopySpeed(1, 2ms);                 // move về chậm (copy 10 byte qua ổ khác)
    const JobId m = f.app->CopyOrMove({Path("/w/a.txt")}, Path("/dst"), true);
    REQUIRE(f.WaitRecorded(m, 1));
    const JobId t = f.app->Remove({Path("/dst/a.txt")}, false);
    REQUIRE(f.WaitRecorded(t, 2));

    // Hai lần Ctrl+Z liền nhau: phải khôi phục /dst/a.txt TRƯỚC rồi mới chuyển nó về /w.
    std::vector<JobType> order;
    f.app->SetUndoSubmittedHandler([&](JobId id, const JobRequest& r) {
        order.push_back(r.type);
        f.lastUndoJob = id;
    });
    REQUIRE(f.app->Undo(f.tab));
    REQUIRE(f.app->Undo(f.tab));
    CHECK(order.size() == 1u);   // lần thứ hai chờ
    REQUIRE(f.host.PumpUntil([&] { return order.size() == 2u; }));
    REQUIRE(f.WaitJob(f.lastUndoJob));
    CHECK(order == (std::vector<JobType>{JobType::Restore, JobType::Move}));
    CHECK(f.fs.SizeOf("/w/a.txt") == 10u);
    CHECK(!f.fs.Exists("/dst/a.txt"));
}
