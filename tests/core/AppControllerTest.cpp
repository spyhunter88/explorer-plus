// Kiểm tra AppController: lệnh thao tác file và "chọn mục khi nó xuất hiện".
// Luồng test đóng vai UI thread (QueueAppHost::PumpUntil).

#include <chrono>
#include <optional>

#include "AppController.h"

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"
#include "fakes/FakeWatcher.h"
#include "fakes/QueueAppHost.h"

using namespace std::chrono_literals;

namespace {

struct AppFixture {
    explicit AppFixture(std::chrono::milliseconds pendingTimeout = 5000ms) {
        fs.AddDir("/w");
        fs.AddFile("/w/a.txt", 10);
        fs.AddDir("/w/sub");
        fs.AddDir("/dst");
        AppControllerOptions o;
        o.vfs.debounce = 5ms;
        o.pendingSelectionTimeout = pendingTimeout;
        app = std::make_unique<AppController>(fs, watcher, host, nullptr, o);
        tab = app->Tabs().NewTab(PaneSide::Left, Path("/w"));
        REQUIRE_LOADED();
    }
    void REQUIRE_LOADED() {
        host.PumpUntil([&] { return app->Tabs().FindTab(tab)->loadState != LoadState::Loading; });
    }
    ~AppFixture() { app.reset(); }

    const TabState& Tab() const { return *app->Tabs().FindTab(tab); }
    std::optional<std::string> FocusName() const {
        const TabState& t = Tab();
        if (!t.selection.focus || !t.view.snapshot) return std::nullopt;
        return std::string(t.view.snapshot->Name(t.view.snapshot->entries[*t.selection.focus]));
    }
    bool WaitJob(JobId id) {
        return host.PumpUntil([&] {
            for (auto& p : app->Jobs()->Snapshot())
                if (p.id == id) return IsFinished(p.state);
            return false;
        });
    }
    // Giả lập watcher báo thư mục đổi, rồi áp các lựa chọn đang chờ (UI gọi mỗi frame).
    bool WaitSelected(const std::string& name) {
        watcher.Fire(Path("/w"), ChangeBatch{});
        return host.PumpUntil([&] {
            app->ApplyPendingSelections();
            return FocusName() == name;
        });
    }

    FakeFileSystem                 fs;
    FakeWatcher                    watcher;
    QueueAppHost                   host;
    std::unique_ptr<AppController> app;
    TabId                          tab = 0;
};

} // namespace

TEST(App_CopyOrMoveSubmitsJob) {
    AppFixture f;
    const JobId id = f.app->CopyOrMove({Path("/w/a.txt")}, Path("/dst"), false);
    REQUIRE(id != 0);
    REQUIRE(f.WaitJob(id));
    CHECK(f.fs.SizeOf("/dst/a.txt") == 10u);
    CHECK(f.fs.Exists("/w/a.txt"));
}

TEST(App_NothingToDo) {
    AppFixture f;
    CHECK(f.app->CopyOrMove({}, Path("/dst"), false) == 0);
    CHECK(f.app->CopyOrMove({Path("/w/a.txt")}, Path(), false) == 0);
    CHECK(f.app->CopyOrMove({Path("/w/a.txt")}, Path("/w"), true) == 0);   // di chuyển vào chỗ đang ở
    CHECK(f.app->CopyOrMove({Path("/w/a.txt")}, Path("/w"), false) != 0);  // copy tại chỗ: "a (2).txt"
    CHECK(f.app->Remove({}, false) == 0);
}

TEST(App_RemoveTrashAndDelete) {
    AppFixture f;
    const JobId t = f.app->Remove({Path("/w/a.txt")}, false);
    REQUIRE(f.WaitJob(t));
    CHECK(f.fs.Trashed() == std::vector<Utf8>{"/w/a.txt"});
    const JobId d = f.app->Remove({Path("/w/sub")}, true);
    REQUIRE(f.WaitJob(d));
    CHECK(!f.fs.Exists("/w/sub"));
}

TEST(App_CreateFolderSelectsIt) {
    AppFixture f;
    std::optional<bool> ok;
    f.app->CreateFolder(f.tab, Path("/w"), "New folder", [&](const Result<void>& r) { ok = r.HasValue(); });
    REQUIRE(f.host.PumpUntil([&] { return ok.has_value(); }));
    CHECK(*ok);
    CHECK(f.fs.Exists("/w/New folder"));
    CHECK(f.WaitSelected("New folder"));
    CHECK(!f.app->HasPendingSelections());
}

TEST(App_RenameSelectsNewNameAndReportsConflict) {
    AppFixture f;
    std::optional<Result<void>> result;
    f.app->Rename(f.tab, Path("/w/a.txt"), "b.txt", [&](const Result<void>& r) { result = r; });
    REQUIRE(f.host.PumpUntil([&] { return result.has_value(); }));
    CHECK(result->HasValue());
    CHECK(f.WaitSelected("b.txt"));

    result.reset();
    f.app->Rename(f.tab, Path("/w/b.txt"), "sub", [&](const Result<void>& r) { result = r; });
    REQUIRE(f.host.PumpUntil([&] { return result.has_value(); }));
    REQUIRE(!result->HasValue());
    CHECK(result->Error().code == FsErrorCode::AlreadyExists);
    CHECK(!f.app->HasPendingSelections());   // thất bại: không chờ chọn gì
}

TEST(App_PendingSelectionOnlyInExpectedDirAndExpires) {
    AppFixture f(150ms);
    f.app->ExpectSelection(f.tab, "a.txt", Path("/other"));   // tab không ở /other: không chọn
    f.app->ApplyPendingSelections();
    CHECK(f.FocusName() != std::optional<std::string>("a.txt"));
    CHECK(f.app->HasPendingSelections());
    f.host.PumpFor(200ms);
    f.app->ApplyPendingSelections();
    CHECK(!f.app->HasPendingSelections());   // hết hạn

    f.app->ExpectSelection(f.tab, "a.txt");   // thư mục nào cũng được
    const auto picked = f.app->ApplyPendingSelections();
    REQUIRE(picked.size() == 1);
    CHECK(picked[0].first == f.tab);
    CHECK(f.FocusName() == std::optional<std::string>("a.txt"));
}

TEST(App_StopJobsThenDestroy) {
    AppFixture f;
    f.fs.AddFile("/w/big", 1000);
    f.fs.SetCopySpeed(10, 2ms);
    f.app->CopyOrMove({Path("/w/big")}, Path("/dst"), false);
    f.host.PumpFor(20ms);
    f.app->StopJobs();   // huỷ job đang chạy, chờ dừng
    CHECK(f.app->Jobs() == nullptr);
    CHECK(f.app->CopyOrMove({Path("/w/a.txt")}, Path("/dst"), false) == 0);
    f.app.reset();
}
