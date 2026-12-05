// Kiểm tra TabManager + VirtualFS với FakeFileSystem, FakeWatcher và QueueAppHost.
// Luồng test đóng vai UI thread: mọi thao tác TabManager và PumpUntil chạy trên nó.

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "TabManager.h"
#include "VirtualFS.h"

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"
#include "fakes/FakeWatcher.h"
#include "fakes/QueueAppHost.h"

using namespace std::chrono_literals;

namespace {

struct Fixture {
    explicit Fixture(TabManagerOptions tabOptions = {}) {
        fs.AddDir("/a");
        fs.AddDir("/a/Sub");
        fs.AddFile("/a/file10.txt", 100);
        fs.AddFile("/a/file2.txt", 20);
        fs.AddFile("/a/.hidden", 1, 0, EntryFlag_Hidden);
        fs.AddFile("/a/Sub/inner.txt", 5);

        VirtualFSOptions vfsOptions;
        vfsOptions.debounce = 5ms;
        vfs = std::make_unique<VirtualFS>(fs, watcher, host, vfsOptions);
        tabs = std::make_unique<TabManager>(*vfs, host, tabOptions);
    }

    ~Fixture() {
        tabs.reset();
        vfs.reset();
    }

    const TabState& Tab(TabId id) const { return *tabs->FindTab(id); }

    bool WaitIdle(TabId id) {
        return host.PumpUntil([&] { return Tab(id).loadState != LoadState::Loading; });
    }

    std::vector<std::string> Rows(TabId id) const {
        std::vector<std::string> out;
        const DirectoryView& v = Tab(id).view;
        for (size_t r = 0; r < v.RowCount(); ++r) out.emplace_back(v.RowName(r));
        return out;
    }

    std::optional<uint32_t> EntryIndex(TabId id, std::string_view name) const {
        const auto& s = *Tab(id).view.snapshot;
        for (size_t i = 0; i < s.entries.size(); ++i)
            if (s.Name(s.entries[i]) == name) return static_cast<uint32_t>(i);
        return std::nullopt;
    }

    std::string EntryName(TabId id, uint32_t index) const {
        const auto& s = *Tab(id).view.snapshot;
        return std::string(s.Name(s.entries[index]));
    }

    FakeFileSystem fs;
    FakeWatcher    watcher;
    QueueAppHost   host;
    std::unique_ptr<VirtualFS>  vfs;
    std::unique_ptr<TabManager> tabs;
};

using Rows_t = std::vector<std::string>;

} // namespace

TEST(Tabs_InitialLoad) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    CHECK(f.Tab(id).loadState == LoadState::Loading);
    REQUIRE(f.WaitIdle(id));

    const TabState& tab = f.Tab(id);
    CHECK(tab.loadState == LoadState::Idle);
    CHECK(tab.currentPath.Str() == "/a");
    CHECK(tab.backStack.empty());
    CHECK(f.Rows(id) == (Rows_t{"Sub", "file2.txt", "file10.txt"}));
    CHECK(f.watcher.WatchCount(Path("/a")) == 1);
    CHECK(f.host.renderRequests > 0);
}

TEST(Tabs_NavigateHistoryAndFocusOnGoUp) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));

    f.tabs->Navigate(id, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");
    CHECK(f.Rows(id) == (Rows_t{"inner.txt"}));
    CHECK(f.watcher.WatchCount(Path("/a")) == 0);       // đã huỷ theo dõi thư mục cũ
    CHECK(f.watcher.WatchCount(Path("/a/Sub")) == 1);

    // Đi lên: focus vào thư mục vừa rời.
    f.tabs->GoUp(id);
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/a");
    REQUIRE(f.Tab(id).selection.focus.has_value());
    CHECK(f.EntryName(id, *f.Tab(id).selection.focus) == "Sub");
    CHECK(f.Tab(id).backStack.size() == 2);   // [/a, /a/Sub]
    CHECK(f.Tab(id).forwardStack.empty());

    f.tabs->GoBack(id);
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");
    CHECK(f.Tab(id).backStack.size() == 1);
    CHECK(f.Tab(id).forwardStack.size() == 1);

    f.tabs->GoForward(id);
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/a");
    CHECK(f.Tab(id).forwardStack.empty());
    CHECK(f.Tab(id).backStack.size() == 2);
}

TEST(Tabs_MultiStepBackAndForward) {
    Fixture f;
    f.fs.AddDir("/a/Sub/Deep");
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/"));
    REQUIRE(f.WaitIdle(id));
    for (const char* p : {"/a", "/a/Sub", "/a/Sub/Deep"}) {
        f.tabs->Navigate(id, Path(p));
        REQUIRE(f.WaitIdle(id));
    }
    // back = [/, /a, /a/Sub], hiện tại /a/Sub/Deep
    REQUIRE(f.Tab(id).backStack.size() == 3);

    f.tabs->GoBack(id, 3);   // nhảy thẳng về "/"
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/");
    CHECK(f.Tab(id).backStack.empty());
    REQUIRE(f.Tab(id).forwardStack.size() == 3);
    CHECK(f.Tab(id).forwardStack.back().Str() == "/a");   // Forward tiếp theo đi đúng từng bước

    f.tabs->GoForward(id, 2);   // → /a/Sub
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");
    REQUIRE(f.Tab(id).backStack.size() == 2);
    CHECK(f.Tab(id).backStack.back().Str() == "/a");
    REQUIRE(f.Tab(id).forwardStack.size() == 1);
    CHECK(f.Tab(id).forwardStack.back().Str() == "/a/Sub/Deep");

    f.tabs->GoBack(id, 5);   // quá số bước: bỏ qua
    f.host.PumpFor(30ms);
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");
}

TEST(Tabs_FailedNavigationStaysOnCurrentDirectory) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));

    f.tabs->Navigate(id, Path("/missing"));
    REQUIRE(f.WaitIdle(id));
    const TabState& tab = f.Tab(id);
    CHECK(tab.loadState == LoadState::Error);
    REQUIRE(tab.lastError.has_value());
    CHECK(tab.lastError->code == FsErrorCode::NotFound);
    CHECK(tab.currentPath.Str() == "/a");
    CHECK(tab.backStack.empty());
    CHECK(f.Rows(id) == (Rows_t{"Sub", "file2.txt", "file10.txt"}));

    f.fs.SetError("/a/Sub", FsErrorCode::AccessDenied);
    f.tabs->Navigate(id, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).lastError && f.Tab(id).lastError->code == FsErrorCode::AccessDenied);
    CHECK(f.Tab(id).currentPath.Str() == "/a");
}

TEST(Tabs_StaleResultIsIgnored) {
    Fixture f;
    f.fs.AddDir("/slow");
    f.fs.AddFile("/slow/x", 1);
    f.fs.SetDelay("/slow", 150ms);

    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));

    f.tabs->Navigate(id, Path("/slow"));
    f.tabs->Navigate(id, Path("/a/Sub"));   // người dùng đổi ý ngay
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");

    f.host.PumpFor(250ms);   // cho lần liệt kê /slow (đã huỷ) kịp trả về
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");
    CHECK(f.Tab(id).loadState == LoadState::Idle);
    CHECK(f.Tab(id).backStack.size() == 1);   // chỉ /a, không có /slow
}

TEST(Tabs_WatcherUpdatePreservesSelectionByName) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));

    auto idx = f.EntryIndex(id, "file2.txt");
    REQUIRE(idx.has_value());
    Selection sel;
    sel.entries = {*idx};
    sel.focus = *idx;
    f.tabs->SetSelection(id, sel);
    f.tabs->SetScrollTop(id, 2);

    f.fs.AddFile("/a/aaa.txt", 1);
    f.fs.Remove("/a/file10.txt");
    ChangeBatch batch;
    batch.changes.push_back({ChangeKind::Added, "aaa.txt", {}});
    batch.changes.push_back({ChangeKind::Removed, "file10.txt", {}});
    f.watcher.Fire(Path("/a"), batch);
    f.watcher.Fire(Path("/a"), batch);   // sự kiện lặp phải được gộp

    REQUIRE(f.host.PumpUntil([&] { return f.Rows(id) == Rows_t{"Sub", "aaa.txt", "file2.txt"}; }));
    const TabState& tab = f.Tab(id);
    REQUIRE(tab.selection.entries.size() == 1);
    CHECK(f.EntryName(id, tab.selection.entries[0]) == "file2.txt");
    REQUIRE(tab.selection.focus.has_value());
    CHECK(f.EntryName(id, *tab.selection.focus) == "file2.txt");
    CHECK(tab.scrollTopRow == 2);
    CHECK(tab.currentPath.Str() == "/a");
    CHECK(tab.backStack.empty());

    f.host.PumpFor(50ms);
    CHECK(f.fs.enumerateCalls == 2);   // 1 lần tải + 1 lần sau debounce
}

// Xoá mục đang focus: focus (và chọn) mục còn lại ngay trước nó, không nhảy về đầu danh sách.
TEST(Tabs_DeletedFocusMovesToPreviousItem) {
    Fixture f;
    f.fs.AddFile("/a/file30.txt", 1);
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));
    REQUIRE(f.Rows(id) == (Rows_t{"Sub", "file2.txt", "file10.txt", "file30.txt"}));

    auto focusName = [&]() -> std::string {
        const TabState& t = f.Tab(id);
        return t.selection.focus ? f.EntryName(id, *t.selection.focus) : std::string("(none)");
    };
    auto selectedNames = [&] {
        std::vector<std::string> out;
        for (uint32_t e : f.Tab(id).selection.entries) out.push_back(f.EntryName(id, e));
        return out;
    };
    auto removeAndWait = [&](std::vector<std::string> names, const Rows_t& expect) {
        ChangeBatch batch;
        for (const auto& n : names) {
            f.fs.Remove("/a/" + n);
            batch.changes.push_back({ChangeKind::Removed, n, {}});
        }
        f.watcher.Fire(Path("/a"), batch);
        return f.host.PumpUntil([&] { return f.Rows(id) == expect; });
    };

    // Chọn file10 + file30 (focus file30), xoá cả hai → focus file2 (mục còn lại ngay trước).
    Selection sel;
    sel.entries = {*f.EntryIndex(id, "file10.txt"), *f.EntryIndex(id, "file30.txt")};
    std::sort(sel.entries.begin(), sel.entries.end());
    sel.anchor = *f.EntryIndex(id, "file10.txt");
    sel.focus = *f.EntryIndex(id, "file30.txt");
    f.tabs->SetSelection(id, sel);
    REQUIRE(removeAndWait({"file10.txt", "file30.txt"}, Rows_t{"Sub", "file2.txt"}));
    CHECK(focusName() == "file2.txt");
    CHECK(selectedNames() == (std::vector<std::string>{"file2.txt"}));
    REQUIRE(f.Tab(id).selection.anchor.has_value());
    CHECK(f.EntryName(id, *f.Tab(id).selection.anchor) == "file2.txt");

    // Mục đầu tiên bị xoá: không có mục trước → mục ngay sau.
    f.fs.AddFile("/a/file5.txt", 1);
    f.watcher.Fire(Path("/a"), ChangeBatch{});
    REQUIRE(f.host.PumpUntil([&] { return f.Rows(id) == Rows_t{"Sub", "file2.txt", "file5.txt"}; }));
    Selection first;
    first.entries = {*f.EntryIndex(id, "Sub")};
    first.anchor = first.focus = *f.EntryIndex(id, "Sub");
    f.tabs->SetSelection(id, first);
    REQUIRE(removeAndWait({"Sub"}, Rows_t{"file2.txt", "file5.txt"}));
    CHECK(focusName() == "file2.txt");

    // Mục khác (không phải focus) bị xoá: giữ nguyên focus.
    REQUIRE(removeAndWait({"file5.txt"}, Rows_t{"file2.txt"}));
    CHECK(focusName() == "file2.txt");
}

TEST(Tabs_SortAndFilterSync) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));

    SortSpec bySizeDesc;
    bySizeDesc.column = SortColumn::Size;
    bySizeDesc.descending = true;
    f.tabs->SetSort(id, bySizeDesc);
    CHECK(f.Rows(id) == (Rows_t{"Sub", "file10.txt", "file2.txt"}));   // ngưỡng mặc định → sort ngay

    FilterSpec filter;
    filter.showHidden = true;
    filter.text = "FILE";
    f.tabs->SetFilter(id, filter);
    CHECK(f.Rows(id) == (Rows_t{"file10.txt", "file2.txt"}));
}

TEST(Tabs_SortAsyncForLargeDirectories) {
    TabManagerOptions options;
    options.asyncSortThreshold = 0;   // mọi thư mục đều sort trên worker
    Fixture f(options);
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));

    SortSpec bySizeDesc;
    bySizeDesc.column = SortColumn::Size;
    bySizeDesc.descending = true;
    f.tabs->SetSort(id, bySizeDesc);
    CHECK(f.Tab(id).sort == bySizeDesc);
    REQUIRE(f.host.PumpUntil([&] { return f.Tab(id).view.sort == bySizeDesc; }));
    CHECK(f.Rows(id) == (Rows_t{"Sub", "file10.txt", "file2.txt"}));
}

TEST(Tabs_SortChangedWhileLoading) {
    Fixture f;
    f.fs.SetDelay("/a", 60ms);
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));

    SortSpec bySize;
    bySize.column = SortColumn::Size;
    f.tabs->SetSort(id, bySize);
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).view.sort == bySize);
    CHECK(f.Rows(id) == (Rows_t{"Sub", "file2.txt", "file10.txt"}));
    CHECK(f.Tab(id).currentPath.Str() == "/a");
}

// Kiểu sắp xếp riêng theo thư mục: TabManager hỏi UI mỗi khi tab đi tới thư mục khác, nhưng không hỏi lại
// khi Refresh (xem TabManagerOptions::sortForFolder, persist/FolderPrefs.h).
TEST(Tabs_SortPerFolder) {
    SortSpec bySize;
    bySize.column = SortColumn::Size;
    bySize.descending = true;
    std::vector<std::string> asked;
    TabManagerOptions options;
    options.sortForFolder = [&](const Path& dir) {
        asked.push_back(dir.Str());
        return dir.Str() == "/a" ? bySize : SortSpec{};
    };
    Fixture f(options);

    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).sort == bySize);
    CHECK(f.Rows(id) == (Rows_t{"Sub", "file10.txt", "file2.txt"}));

    f.tabs->Refresh(id);
    REQUIRE(f.WaitIdle(id));
    CHECK(asked == std::vector<std::string>{"/a"});   // Refresh không hỏi lại

    f.tabs->Navigate(id, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).sort == SortSpec{});              // thư mục chưa có thiết lập riêng → mặc định

    f.tabs->GoBack(id);
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).sort == bySize);                  // quay lại thì lấy lại sort của thư mục đó
    CHECK(asked == (std::vector<std::string>{"/a", "/a/Sub", "/a"}));
}

TEST(Tabs_RefreshKeepsSelection) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));
    auto idx = f.EntryIndex(id, "file10.txt");
    REQUIRE(idx.has_value());
    Selection sel;
    sel.entries = {*idx};
    f.tabs->SetSelection(id, sel);

    f.fs.AddFile("/a/0first", 1);
    f.tabs->Refresh(id);
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Rows(id).size() == 4);
    REQUIRE(f.Tab(id).selection.entries.size() == 1);
    CHECK(f.EntryName(id, f.Tab(id).selection.entries[0]) == "file10.txt");
    CHECK(f.Tab(id).backStack.empty());
}

TEST(Tabs_CloseAndActivate) {
    Fixture f;
    const TabId first = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    CHECK(!f.tabs->CloseTab(first));   // tab cuối của panel

    const TabId second = f.tabs->NewTab(PaneSide::Left, Path("/a/Sub"));
    const TabId right = f.tabs->NewTab(PaneSide::Right, Path("/a"));
    CHECK(f.tabs->State().Pane(PaneSide::Left).activeTab == 1);

    f.tabs->ActivateTab(first);
    CHECK(f.tabs->State().Pane(PaneSide::Left).activeTab == 0);
    CHECK(f.tabs->State().activePane == PaneSide::Left);

    CHECK(f.tabs->CloseTab(first));
    CHECK(f.tabs->FindTab(first) == nullptr);
    CHECK(f.tabs->State().Pane(PaneSide::Left).tabs.size() == 1);
    CHECK(f.tabs->State().Pane(PaneSide::Left).activeTab == 0);

    f.tabs->ActivateTab(right);
    CHECK(f.tabs->State().activePane == PaneSide::Right);

    // Kết quả của tab đã đóng không gây lỗi.
    REQUIRE(f.WaitIdle(second));
    REQUIRE(f.WaitIdle(right));
    CHECK(f.Rows(second) == (Rows_t{"inner.txt"}));
}

TEST(Tabs_MoveTabReordersAndCrossesPanes) {
    Fixture f;
    const TabId a = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    const TabId b = f.tabs->NewTab(PaneSide::Left, Path("/a/Sub"));
    const TabId c = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    auto order = [&](PaneSide side) {
        std::vector<TabId> ids;
        for (const auto& t : f.tabs->State().Pane(side).tabs) ids.push_back(t.id);
        return ids;
    };

    // Cùng panel: khe tính trước khi gỡ tab ra.
    CHECK(f.tabs->MoveTab(a, PaneSide::Left, 3));   // a ra cuối
    CHECK(order(PaneSide::Left) == (std::vector<TabId>{b, c, a}));
    CHECK(f.tabs->State().Pane(PaneSide::Left).activeTab == 2);
    CHECK(f.tabs->MoveTab(a, PaneSide::Left, 0));   // a về đầu
    CHECK(order(PaneSide::Left) == (std::vector<TabId>{a, b, c}));
    CHECK(f.tabs->MoveTab(b, PaneSide::Left, 2));   // khe ngay sau chính nó: không đổi
    CHECK(order(PaneSide::Left) == (std::vector<TabId>{a, b, c}));

    // Sang panel khác: giữ tab (cùng id, lịch sử), panel đích thành panel đang hoạt động.
    const TabId r = f.tabs->NewTab(PaneSide::Right, Path("/a"));
    f.tabs->ActivateTab(c);
    CHECK(f.tabs->MoveTab(b, PaneSide::Right, 0));
    CHECK(order(PaneSide::Left) == (std::vector<TabId>{a, c}));
    CHECK(order(PaneSide::Right) == (std::vector<TabId>{b, r}));
    CHECK(f.tabs->State().Pane(PaneSide::Left).activeTab == 1);   // vẫn là c
    CHECK(f.tabs->State().Pane(PaneSide::Right).activeTab == 0);
    CHECK(f.tabs->State().activePane == PaneSide::Right);
    REQUIRE(f.WaitIdle(b));
    CHECK(f.Rows(b) == (Rows_t{"inner.txt"}));   // lần liệt kê đang chạy vẫn về đúng tab

    // Không được làm rỗng một panel.
    CHECK(f.tabs->MoveTab(a, PaneSide::Right, 0));
    CHECK(!f.tabs->MoveTab(c, PaneSide::Right, 0));
    CHECK(!f.tabs->MoveTab(12345, PaneSide::Left, 0));
}

TEST(Tabs_DeletedDirectoryOffersGoToParent) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(id));

    f.fs.Remove("/a/Sub");
    f.watcher.Fire(Path("/a/Sub"), ChangeBatch{});
    REQUIRE(f.host.PumpUntil([&] {
        return f.Tab(id).lost && f.Tab(id).lost->parentStatus != ParentStatus::Checking;
    }));

    const TabState& tab = f.Tab(id);
    CHECK(tab.loadState == LoadState::Error);
    CHECK(tab.lost->error.code == FsErrorCode::NotFound);
    CHECK(tab.lost->parentStatus == ParentStatus::Available);
    REQUIRE(tab.lost->parent.has_value());
    CHECK(tab.lost->parent->Str() == "/a");
    CHECK(f.Rows(id) == (Rows_t{"inner.txt"}));   // vẫn hiện nội dung cũ

    // Tab duy nhất của panel → không đóng được.
    CHECK(!f.tabs->CanCloseTab(id));
    CHECK(!f.tabs->ResolveLostDirectory(id, LostDirectoryAction::CloseTab));

    CHECK(f.tabs->ResolveLostDirectory(id, LostDirectoryAction::GoToParent));
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).currentPath.Str() == "/a");
    CHECK(!f.Tab(id).lost.has_value());
    CHECK(f.Tab(id).loadState == LoadState::Idle);
    CHECK(f.Tab(id).backStack.empty());   // thư mục đã mất không vào lịch sử
    CHECK(f.Rows(id) == (Rows_t{"file2.txt", "file10.txt"}));
}

TEST(Tabs_DeletedDirectoryWithoutParentOnlyOffersClose) {
    Fixture f;
    const TabId keep = f.tabs->NewTab(PaneSide::Right, Path("/"));
    const TabId id = f.tabs->NewTab(PaneSide::Right, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(keep));
    REQUIRE(f.WaitIdle(id));

    f.fs.Remove("/a");   // xoá cả thư mục cha
    f.watcher.Fire(Path("/a/Sub"), ChangeBatch{});
    REQUIRE(f.host.PumpUntil([&] {
        return f.Tab(id).lost && f.Tab(id).lost->parentStatus != ParentStatus::Checking;
    }));
    CHECK(f.Tab(id).lost->parentStatus == ParentStatus::Missing);
    CHECK(!f.tabs->ResolveLostDirectory(id, LostDirectoryAction::GoToParent));

    CHECK(f.tabs->CanCloseTab(id));
    CHECK(f.tabs->ResolveLostDirectory(id, LostDirectoryAction::CloseTab));
    CHECK(f.tabs->FindTab(id) == nullptr);
    CHECK(f.tabs->FindTab(keep) != nullptr);
}

TEST(Tabs_RefreshOfDeletedDirectoryMarksLost) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(id));

    f.fs.Remove("/a/Sub");
    f.tabs->Refresh(id);
    REQUIRE(f.host.PumpUntil([&] {
        return f.Tab(id).lost && f.Tab(id).lost->parentStatus == ParentStatus::Available;
    }));
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");

    // Thư mục được tạo lại → Refresh thành công thì hết trạng thái "mất".
    f.fs.AddDir("/a/Sub");
    f.fs.AddFile("/a/Sub/new.txt", 1);
    f.tabs->Refresh(id);
    REQUIRE(f.WaitIdle(id));
    CHECK(!f.Tab(id).lost.has_value());
    CHECK(f.Tab(id).loadState == LoadState::Idle);
    CHECK(f.Rows(id) == (Rows_t{"new.txt"}));
}

TEST(Tabs_GoToParentThatFailsKeepsLostState) {
    Fixture f;
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(id));

    f.fs.Remove("/a/Sub");
    f.watcher.Fire(Path("/a/Sub"), ChangeBatch{});
    REQUIRE(f.host.PumpUntil([&] {
        return f.Tab(id).lost && f.Tab(id).lost->parentStatus == ParentStatus::Available;
    }));

    f.fs.SetError("/a", FsErrorCode::AccessDenied);   // cha bị khoá ngay sau khi kiểm tra
    CHECK(f.tabs->ResolveLostDirectory(id, LostDirectoryAction::GoToParent));
    REQUIRE(f.WaitIdle(id));
    CHECK(f.Tab(id).loadState == LoadState::Error);
    CHECK(f.Tab(id).lastError && f.Tab(id).lastError->code == FsErrorCode::AccessDenied);
    CHECK(f.Tab(id).lost.has_value());
    CHECK(f.Tab(id).currentPath.Str() == "/a/Sub");
}

TEST(Tabs_ShutdownWithWorkInFlight) {
    QueueAppHost host;
    FakeFileSystem fs;
    FakeWatcher watcher;
    fs.AddDir("/slow");
    fs.SetDelay("/slow", 100ms);
    fs.AddDir("/fast");
    {
        VirtualFS vfs(fs, watcher, host);
        TabManager tabs(vfs, host);
        tabs.NewTab(PaneSide::Left, Path("/slow"));
        const TabId fast = tabs.NewTab(PaneSide::Right, Path("/fast"));
        host.PumpUntil([&] { return tabs.FindTab(fast)->loadState == LoadState::Idle; });
        watcher.Fire(Path("/fast"), ChangeBatch{});
        // TabManager và VirtualFS bị huỷ khi còn việc đang chạy / chờ.
    }
    CHECK(watcher.WatchCount(Path("/fast")) == 0);
    host.PumpFor(150ms);   // task còn trong hàng đợi UI phải bị bỏ qua an toàn
    CHECK(true);
}

TEST(Tabs_SameDirectoryShareOneWatchAndOneReload) {
    Fixture f;
    const TabId left = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    const TabId right = f.tabs->NewTab(PaneSide::Right, Path("/a"));
    REQUIRE(f.WaitIdle(left));
    REQUIRE(f.WaitIdle(right));
    CHECK(f.watcher.WatchCount(Path("/a")) == 1);   // một lần theo dõi OS cho cả hai tab
    const int loads = f.fs.enumerateCalls;

    f.fs.AddFile("/a/new.txt", 1);
    f.watcher.Fire(Path("/a"), ChangeBatch{});
    REQUIRE(f.host.PumpUntil([&] {
        return f.EntryIndex(left, "new.txt").has_value() && f.EntryIndex(right, "new.txt").has_value();
    }));
    f.host.PumpFor(30ms);
    CHECK(f.fs.enumerateCalls == loads + 1);   // liệt kê lại một lần, phát cho cả hai

    f.tabs->Navigate(right, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(right));
    CHECK(f.watcher.WatchCount(Path("/a")) == 1);   // tab trái vẫn theo dõi
    f.tabs->Navigate(left, Path("/a/Sub"));
    REQUIRE(f.WaitIdle(left));
    CHECK(f.watcher.WatchCount(Path("/a")) == 0);
    CHECK(f.watcher.WatchCount(Path("/a/Sub")) == 1);
}

TEST(Tabs_BackgroundTabPausedUntilActivated) {
    Fixture f;
    const TabId background = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(background));
    const TabId front = f.tabs->NewTab(PaneSide::Left, Path("/a/Sub"));   // tab mới thành tab đang mở
    REQUIRE(f.WaitIdle(front));
    const int loads = f.fs.enumerateCalls;

    // Thư mục của tab nền đổi: không liệt kê lại khi tab còn ẩn.
    f.fs.AddFile("/a/new.txt", 1);
    f.watcher.Fire(Path("/a"), ChangeBatch{});
    f.host.PumpFor(40ms);
    CHECK(f.fs.enumerateCalls == loads);
    CHECK(!f.EntryIndex(background, "new.txt").has_value());

    // Mở lại tab: làm mới đúng một lần.
    f.tabs->ActivateTab(background);
    REQUIRE(f.host.PumpUntil([&] { return f.EntryIndex(background, "new.txt").has_value(); }));
    f.host.PumpFor(30ms);
    CHECK(f.fs.enumerateCalls == loads + 1);

    // Không có thay đổi trong lúc ẩn: chuyển qua lại không liệt kê lại.
    f.tabs->ActivateTab(front);
    f.tabs->ActivateTab(background);
    f.host.PumpFor(30ms);
    CHECK(f.fs.enumerateCalls == loads + 1);

    // Thư mục của tab nền bị xoá: phát hiện khi mở lại tab.
    f.tabs->ActivateTab(front);
    f.fs.Remove("/a/Sub/inner.txt");
    f.fs.Remove("/a/Sub");
    f.watcher.Fire(Path("/a/Sub"), ChangeBatch{});   // tab đang mở: liệt kê lại → mất thư mục
    REQUIRE(f.host.PumpUntil([&] { return f.Tab(front).lost.has_value(); }));
}

TEST(Vfs_SubscribeSameDirDifferentSpellingSharesWatch) {
    Fixture f;
    f.fs.SetCaseInsensitive(true);
    const auto a = f.vfs->Subscribe(Path("/a"), [](Result<SnapshotPtr>) {});
    const auto b = f.vfs->Subscribe(Path("/A/"), [](Result<SnapshotPtr>) {});
    CHECK(f.watcher.TotalCount() == 1);   // một lần theo dõi OS cho cả hai cách viết
    f.vfs->Unsubscribe(a);
    CHECK(f.watcher.TotalCount() == 1);
    f.vfs->Unsubscribe(b);
    CHECK(f.watcher.TotalCount() == 0);
}

// ----- VirtualFS: hàng đợi I/O theo gốc -----

TEST(Vfs_SlowRootDoesNotBlockOtherRoot) {
    Fixture f;
    for (const char* d : {"//slow/share/a", "//slow/share/b", "//slow/share/c"}) {
        f.fs.AddDir(d);
        f.fs.SetDelay(d, 1500ms);
    }
    CancellationSource cancel;
    int slowDone = 0;
    for (const char* d : {"//slow/share/a", "//slow/share/b", "//slow/share/c"})
        f.vfs->Load(Path(d), 1, {}, {}, cancel.Token(), [&](uint64_t, Result<DirectoryView>) { ++slowDone; });

    bool fastDone = false;
    f.vfs->Load(Path("/a"), 2, {}, {}, CancellationToken{}, [&](uint64_t, Result<DirectoryView> r) {
        fastDone = r.HasValue();
    });
    REQUIRE(f.host.PumpUntil([&] { return fastDone; }, 1000ms));
    CHECK(slowDone == 0);   // thư mục ở ổ khác về trước, không chờ sau ổ chậm
    cancel.Cancel();
    CHECK(f.host.PumpUntil([&] { return slowDone == 3; }, 3000ms));
}

TEST(Vfs_PerRootConcurrencyIsBounded) {
    FakeFileSystem fs;
    FakeWatcher watcher;
    QueueAppHost host;
    VirtualFSOptions options;
    options.perRootConcurrency = 2;
    VirtualFS vfs(fs, watcher, host, options);
    for (int i = 0; i < 5; ++i) {
        const Utf8 d = "//srv/share/d" + std::to_string(i);
        fs.AddDir(d);
        fs.SetDelay(d, 150ms);
    }
    int done = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 5; ++i)
        vfs.Load(Path("//srv/share/d" + std::to_string(i)), 1, {}, {}, CancellationToken{},
                 [&](uint64_t, Result<DirectoryView>) { ++done; });
    REQUIRE(host.PumpUntil([&] { return done == 5; }, 3000ms));
    // 5 việc, tối đa 2 cùng lúc → ít nhất 3 lượt × 150 ms.
    CHECK(std::chrono::steady_clock::now() - start >= 440ms);
    CHECK(fs.maxConcurrentEnumerate <= 2);
}

TEST(Vfs_BuildViewNotBlockedByIo) {
    Fixture f;
    f.fs.AddDir("/slow");
    f.fs.SetDelay("/slow", 1500ms);
    CancellationSource cancel;
    for (int i = 0; i < 4; ++i)
        f.vfs->Load(Path("/slow"), 1, {}, {}, cancel.Token(), [](uint64_t, Result<DirectoryView>) {});

    auto snap = std::make_shared<DirectorySnapshot>();
    snap->path = Path("/x");
    bool built = false;
    f.vfs->BuildView(snap, 7, {}, {}, CancellationToken{}, [&](uint64_t g, Result<DirectoryView> r) {
        built = g == 7 && r.HasValue();
    });
    CHECK(f.host.PumpUntil([&] { return built; }, 1000ms));
    cancel.Cancel();
}

TEST(Vfs_ShutdownWithQueuedTasks) {
    Fixture f;
    f.fs.AddDir("/slow");
    f.fs.SetDelay("/slow", 300ms);
    int calls = 0;
    for (int i = 0; i < 6; ++i)
        f.vfs->Load(Path("/slow"), 1, {}, {}, CancellationToken{}, [&](uint64_t, Result<DirectoryView>) { ++calls; });
    f.tabs.reset();
    f.vfs.reset();   // chờ việc đang chạy, bỏ việc đang xếp hàng
    f.host.PumpFor(50ms);
    CHECK(calls == 0);   // không callback nào chạy sau khi VirtualFS bị huỷ
}

// ----- VirtualFS: debounce thích ứng -----

TEST(Vfs_DebounceGrowsWithListCost) {
    FakeFileSystem fs;
    FakeWatcher watcher;
    QueueAppHost host;
    VirtualFSOptions options;
    options.debounce = 5ms;
    VirtualFS vfs(fs, watcher, host, options);
    fs.AddDir("/big");
    fs.SetDelay("/big", 250ms);   // giả lập thư mục liệt kê lâu
    int updates = 0;
    const auto id = vfs.Subscribe(Path("/big"), [&](Result<SnapshotPtr>) { ++updates; });

    // Thay đổi liên tục trong 2,5 giây (tải xuống / giải nén vào thư mục đang mở).
    const auto until = std::chrono::steady_clock::now() + 2500ms;
    while (std::chrono::steady_clock::now() < until) {
        watcher.Fire(Path("/big"), ChangeBatch{});
        host.PumpFor(20ms);
    }
    // Debounce cố định: ~2500 / 255 ≈ 9-10 lần liệt kê lại. Thích ứng (4 × 250 ms): ~2-3 lần.
    CHECK(fs.enumerateCalls <= 4);
    CHECK(updates >= 1);
    vfs.Unsubscribe(id);
}

TEST(Vfs_FastDirKeepsBaseDebounce) {
    Fixture f;
    int updates = 0;
    const auto id = f.vfs->Subscribe(Path("/a"), [&](Result<SnapshotPtr>) { ++updates; });
    for (int i = 0; i < 3; ++i) {
        f.watcher.Fire(Path("/a"), ChangeBatch{});
        REQUIRE(f.host.PumpUntil([&] { return updates == i + 1; }, 500ms));
    }
    f.vfs->Unsubscribe(id);
}

TEST(Vfs_UnsubscribeCancelsRelist) {
    FakeFileSystem fs;
    FakeWatcher watcher;
    QueueAppHost host;
    VirtualFSOptions options;
    options.debounce = 1ms;
    auto vfs = std::make_unique<VirtualFS>(fs, watcher, host, options);
    fs.AddDir("/slow");
    fs.SetDelay("/slow", 5000ms);
    int updates = 0;
    const auto id = vfs->Subscribe(Path("/slow"), [&](Result<SnapshotPtr>) { ++updates; });
    watcher.Fire(Path("/slow"), ChangeBatch{});
    REQUIRE(host.PumpUntil([&] { return fs.enumerateCalls == 1; }, 1000ms));   // đang liệt kê lại

    const auto start = std::chrono::steady_clock::now();
    vfs->Unsubscribe(id);
    vfs.reset();   // join worker: chỉ nhanh nếu lần liệt kê lại đã bị huỷ
    CHECK(std::chrono::steady_clock::now() - start < 1000ms);
    host.PumpFor(30ms);
    CHECK(updates == 0);
}

// ----- VirtualFS: vùng I/O chậm / chết -----

// Thư mục đồng bộ cloud (điện thoại, OneDrive) nằm trên cùng ổ với SSD nhưng là vùng riêng: kẹt ở đó không
// chiếm chỗ của ổ.
TEST(Vfs_CloudDomainOnSameDriveDoesNotBlockLocal) {
    Fixture f;
    f.fs.SetDomain("/phone", "cloud:/phone");
    for (const char* d : {"/phone/DCIM", "/phone/Download", "/phone/Music"}) {
        f.fs.AddDir(d);
        f.fs.SetHang(d);
    }
    f.fs.AddDir("/phone");
    for (const char* d : {"/phone/DCIM", "/phone/Download", "/phone/Music"})
        f.vfs->Load(Path(d), 1, {}, {}, CancellationToken{}, [](uint64_t, Result<DirectoryView>) {});
    REQUIRE(f.host.PumpUntil([&] { return f.fs.hungEnumerate == 2; }, 1000ms));   // 2 chỗ của vùng cloud

    bool localDone = false;
    f.vfs->Load(Path("/a"), 2, {}, {}, CancellationToken{}, [&](uint64_t, Result<DirectoryView> r) {
        localDone = r.HasValue();
    });
    CHECK(f.host.PumpUntil([&] { return localDone; }, 1000ms));
    CHECK(f.vfs->DomainStatus(Path("/a")).running == 0);
    CHECK(f.vfs->DomainStatus(Path("/phone/DCIM")).running == 2);
    CHECK(f.vfs->DomainStatus(Path("/phone/DCIM")).queued == 1);
    f.fs.ReleaseHangs();
}

// Luồng kẹt trong lời gọi OS không lấy lại được: nhiều share chết cùng lúc vẫn không làm cạn pool.
TEST(Vfs_StuckThreadsDoNotStarvePool) {
    Fixture f;
    for (int i = 0; i < 6; ++i)
        for (const char* sub : {"/x", "/y"}) {
            const Utf8 d = "//dead" + std::to_string(i) + "/share" + sub;
            f.fs.AddDir(d);
            f.fs.SetHang(d);
            f.vfs->Load(Path(d), 1, {}, {}, CancellationToken{}, [](uint64_t, Result<DirectoryView>) {});
        }
    REQUIRE(f.host.PumpUntil([&] { return f.fs.hungEnumerate == 12; }, 2000ms));   // trước đây: tối đa 8 luồng

    bool localDone = false;
    f.vfs->Load(Path("/a"), 2, {}, {}, CancellationToken{}, [&](uint64_t, Result<DirectoryView> r) {
        localDone = r.HasValue();
    });
    CHECK(f.host.PumpUntil([&] { return localDone; }, 1000ms));
    f.fs.ReleaseHangs();
}

// Tab rời khỏi thư mục đang xếp hàng sau các việc kẹt: callback Cancelled về ngay, không chờ tới lượt.
TEST(Vfs_CancelledQueuedLoadDoesNotWaitForStuckDomain) {
    Fixture f;
    for (const char* d : {"//dead/share/a", "//dead/share/b", "//dead/share/c"}) {
        f.fs.AddDir(d);
        f.fs.SetHang(d);
    }
    f.vfs->Load(Path("//dead/share/a"), 1, {}, {}, CancellationToken{}, [](uint64_t, Result<DirectoryView>) {});
    f.vfs->Load(Path("//dead/share/b"), 1, {}, {}, CancellationToken{}, [](uint64_t, Result<DirectoryView>) {});
    REQUIRE(f.host.PumpUntil([&] { return f.fs.hungEnumerate == 2; }, 1000ms));

    CancellationSource cancel;
    std::optional<FsErrorCode> code;
    f.vfs->Load(Path("//dead/share/c"), 3, {}, {}, cancel.Token(), [&](uint64_t, Result<DirectoryView> r) {
        code = r ? FsErrorCode::Unknown : r.Error().code;
    });
    f.host.PumpFor(30ms);
    CHECK(!code);   // còn xếp hàng
    cancel.Cancel();
    f.vfs->Load(Path("/a"), 4, {}, {}, CancellationToken{}, [](uint64_t, Result<DirectoryView>) {});   // đánh thức pool
    CHECK(f.host.PumpUntil([&] { return code.has_value(); }, 1000ms));
    CHECK(code == FsErrorCode::Cancelled);
    CHECK(f.fs.hungEnumerate == 2);   // không gọi Enumerate cho việc đã huỷ
    f.fs.ReleaseHangs();
}

TEST(Vfs_UnresponsiveDomainFailsFastAndRecovers) {
    FakeFileSystem fs;
    FakeWatcher watcher;
    QueueAppHost host;
    VirtualFSOptions options;
    options.slowAfter = 20ms;
    options.unresponsiveAfter = 80ms;
    auto vfs = std::make_unique<VirtualFS>(fs, watcher, host, options);
    fs.AddDir("/a");
    for (const char* d : {"//nas/share/a", "//nas/share/b"}) {
        fs.AddDir(d);
        fs.SetHang(d);
    }
    int stuckDone = 0;
    for (const char* d : {"//nas/share/a", "//nas/share/b"})
        vfs->Load(Path(d), 1, {}, {}, CancellationToken{}, [&](uint64_t, Result<DirectoryView>) { ++stuckDone; });
    REQUIRE(host.PumpUntil([&] { return fs.hungEnumerate == 2; }, 1000ms));
    CHECK(vfs->DomainStatus(Path("//nas/share/x")).health != IoDomainHealth::Unresponsive);
    REQUIRE(host.PumpUntil([&] { return vfs->DomainStatus(Path("//nas/share/x")).health == IoDomainHealth::Unresponsive; },
                           1000ms));
    CHECK(vfs->DomainStatus(Path("/a")).health == IoDomainHealth::Healthy);

    std::optional<FsErrorCode> code;
    const auto start = std::chrono::steady_clock::now();
    vfs->Load(Path("//nas/share/c"), 2, {}, {}, CancellationToken{}, [&](uint64_t, Result<DirectoryView> r) {
        code = r ? FsErrorCode::Unknown : r.Error().code;
    });
    REQUIRE(host.PumpUntil([&] { return code.has_value(); }, 500ms));
    CHECK(code == FsErrorCode::NetworkUnavailable);
    CHECK(std::chrono::steady_clock::now() - start < 200ms);

    fs.ReleaseHangs();   // share sống lại
    REQUIRE(host.PumpUntil([&] { return stuckDone == 2; }, 1000ms));
    CHECK(vfs->DomainStatus(Path("//nas/share/x")).health == IoDomainHealth::Healthy);
    vfs.reset();
}

TEST(Tabs_CancelLoadStaysInCurrentFolderAndIgnoresLateResult) {
    Fixture f;
    f.fs.AddDir("//nas/share/big");
    f.fs.AddFile("//nas/share/big/late.txt", 1);
    f.fs.SetHang("//nas/share/big");
    const TabId id = f.tabs->NewTab(PaneSide::Left, Path("/a"));
    REQUIRE(f.WaitIdle(id));
    f.tabs->Navigate(id, Path("//nas/share/big"));
    CHECK(f.Tab(id).loadState == LoadState::Loading);
    CHECK(std::chrono::steady_clock::now() - f.Tab(id).loadStartedAt < 1000ms);
    REQUIRE(f.host.PumpUntil([&] { return f.fs.hungEnumerate == 1; }, 1000ms));

    CHECK(f.tabs->CancelLoad(id));
    CHECK(f.Tab(id).loadState == LoadState::Idle);
    CHECK(!f.Tab(id).pendingNav);
    CHECK(f.Tab(id).currentPath == Path("/a"));
    CHECK(!f.tabs->CancelLoad(id));   // không còn gì để huỷ

    f.fs.ReleaseHangs();   // OS trả về thành công sau khi người dùng đã huỷ
    f.host.PumpFor(100ms);
    CHECK(f.Tab(id).currentPath == Path("/a"));
    CHECK(f.Tab(id).loadState == LoadState::Idle);
    CHECK(f.Rows(id).size() == 3);   // vẫn là nội dung của /a (Sub, file10, file2; .hidden bị ẩn)
}
