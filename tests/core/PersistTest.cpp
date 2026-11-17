// Kiểm tra core/persist (session.txt, settings.txt, folders.txt, workspaces.txt) và core/RecentFilter.

#include <string>

#include "RecentFilter.h"
#include "persist/FolderPrefs.h"
#include "persist/SessionFile.h"
#include "persist/SharedSettings.h"
#include "persist/WorkspaceStore.h"

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"

// ----- session.txt -----

TEST(Persist_SessionRoundTrip) {
    Session s;
    s.activePane = PaneSide::Right;
    s.dualPane = true;
    s.showHidden = true;
    s.viewMode = 3;
    s.columnWidths[0] = 360.5f;
    s.columnWidths[3] = 150;
    s.columnOrder = std::vector<int>{0, 3, 1};
    s.previewWidth = 280;
    s.sidebarCollapsed = 5;
    s.placement = WindowPlacement{2, 3, -10, 20, 1200, 900};
    s.tabs = {{PaneSide::Left, Path("C:/Dự án"), true}, {PaneSide::Right, Path("//srv/share/a,b"), false}};

    const Session r = ParseSession(SerializeSession(s));
    CHECK(r.activePane == PaneSide::Right);
    CHECK(r.dualPane && r.showHidden);
    CHECK(r.viewMode == 3);
    CHECK(r.columnWidths[0] == 360.5f && r.columnWidths[3] == 150);
    CHECK(r.columnOrder == s.columnOrder);
    CHECK(r.previewWidth == 280);
    CHECK(r.sidebarCollapsed == 5u);
    REQUIRE(r.placement.has_value());
    CHECK(r.placement->left == -10 && r.placement->bottom == 900 && r.placement->showCmd == 3);
    REQUIRE(r.tabs.size() == 2);
    CHECK(r.tabs[0].path == Path("C:/Dự án") && r.tabs[0].active);
    CHECK(r.tabs[1].side == PaneSide::Right && r.tabs[1].path == Path("//srv/share/a,b"));
    CHECK(!r.hasLegacy);
}

TEST(Persist_SessionReadsOldFormatAndSkipsJunk) {
    const Session s = ParseSession(
        "columns=300,90,140\r\n"      // định dạng cột cũ
        "garbage line\r\n"
        "window=0,1,50,50,10,10\r\n"   // phải < trái: bỏ
        "tab=L,1,\r\n"                 // đường dẫn rỗng: bỏ
        "tab=X\r\n"
        "pin=D:/Work\r\n"              // khoá dùng chung kiểu cũ (≤ 0.8.0)
        "confirmTrash=0\r\n"
        "tab=R,0,C:/x\r\n");
    CHECK(s.columns[0] == 300 && s.columns[2] == 140);
    CHECK(!s.placement.has_value());
    REQUIRE(s.tabs.size() == 1);
    CHECK(s.tabs[0].path == Path("C:/x"));
    CHECK(s.hasLegacy);
    REQUIRE(s.legacy.pinned.size() == 1);
    CHECK(s.legacy.pinned[0] == Path("D:/Work"));
    CHECK(!s.legacy.confirmTrash);
    CHECK(SerializeSession(s).find("pin=") == std::string::npos);   // không ghi lại khoá dùng chung
}

// ----- settings.txt -----

TEST(Persist_SharedSettingsRoundTrip) {
    SharedSettings s;
    s.confirmTrash = false;
    s.windowsFileDialogs = true;
    s.compactMenu = false;
    s.contextMenuItems = 0x5F;
    s.recentIgnorePaths = {"%TEMP%", "C:/Build"};
    s.recentIgnoreTypes = ".tmp; .log";
    s.recentShow = 2;
    s.recentCount = 12;
    s.workspacesEnabled = false;
    s.workspaceMaxTabs = 9;
    s.jumpListSources = 4;
    s.jumpShortcuts = {Path("D:/a")};
    s.pinned = {Path("C:/Dự án"), Path("D:/b")};
    s.recentHidden = {Path("C:/x.txt")};

    const SharedSettings r = ParseSharedSettings(SerializeSharedSettings(s));
    CHECK(!r.confirmTrash && r.windowsFileDialogs && !r.compactMenu);
    CHECK(r.contextMenuItems == 0x5Fu);
    CHECK(r.recentIgnorePaths == s.recentIgnorePaths);
    CHECK(r.recentIgnoreTypes == s.recentIgnoreTypes);
    CHECK(r.recentShow == 2 && r.recentCount == 12);
    CHECK(!r.workspacesEnabled && r.workspaceMaxTabs == 9);
    CHECK(r.jumpListSources == 4u);
    CHECK(r.jumpShortcuts == s.jumpShortcuts);
    CHECK(r.pinned == s.pinned);
    CHECK(r.recentHidden == s.recentHidden);
}

TEST(Persist_SharedSettingsClampsAndOldKeys) {
    const SharedSettings s = ParseSharedSettings("recentCount=99\nworkspaceMaxTabs=500\nrecentShow=7\nrecentHideFolders=1\n");
    CHECK(s.recentCount == 20);
    CHECK(s.workspaceMaxTabs == 50);
    CHECK(s.recentShow == 1);   // khoá cũ "recentHideFolders=1" = chỉ file; recentShow=7 không hợp lệ bị bỏ
    CHECK(s.contextMenuItems == 0xFFFFFFFFu);   // không có khoá: mặc định bật hết
}

// ----- folders.txt (thiết lập theo từng thư mục) -----

TEST(Persist_FolderPrefsRoundTrip) {
    FolderPrefs p;
    SortSpec bySize;
    bySize.column = SortColumn::Size;
    bySize.descending = true;
    bySize.directoriesFirst = false;
    p.NoteOpens(Path("C:/Dự án, chính"), "C:/DỰ ÁN, CHÍNH");
    p.SetSort(Path("C:/Dự án, chính"), "C:/DỰ ÁN, CHÍNH", bySize);
    p.NoteOpens(Path("D:/plain"), "D:/PLAIN", 4);

    const FolderPrefs r = ParseFolderPrefs(SerializeFolderPrefs(p));
    REQUIRE(r.items.size() == 2);
    CHECK(r.items[0].path == Path("C:/Dự án, chính"));   // dấu phẩy trong đường dẫn không làm hỏng dòng
    CHECK(r.items[0].opens == 1);
    REQUIRE(r.SortFor(DefaultPathKey(Path("C:/Dự án, chính"))).has_value());
    CHECK(*r.SortFor(DefaultPathKey(Path("C:/Dự án, chính"))) == bySize);
    CHECK(r.items[1].opens == 4);
    CHECK(!r.SortFor(DefaultPathKey(Path("D:/plain"))).has_value());   // chỉ mở, chưa đổi sắp xếp
    CHECK(!r.SortFor("D:/nowhere").has_value());
    CHECK(r.clock > r.items[1].stamp);
}

TEST(Persist_FolderPrefsPruneKeepsPinnedAndMostUsed) {
    FolderPrefs p;
    p.NoteOpens(Path("C:/quick"), "C:/QUICK");       // ít dùng nhưng được bảo vệ
    p.NoteOpens(Path("C:/busy"), "C:/BUSY", 50);
    p.NoteOpens(Path("C:/old"), "C:/OLD", 1);
    p.NoteOpens(Path("C:/new"), "C:/NEW", 1);        // cùng số lần mở với "old" nhưng mới hơn

    p.Prune({"C:/QUICK"}, 3);
    REQUIRE(p.items.size() == 3);
    CHECK(p.Find("C:/QUICK") != nullptr);
    CHECK(p.Find("C:/BUSY") != nullptr);
    CHECK(p.Find("C:/NEW") != nullptr);
    CHECK(p.Find("C:/OLD") == nullptr);
}

TEST(Persist_FolderPrefsSkipsBrokenLines) {
    const FolderPrefs r = ParseFolderPrefs(
        "folder=sd\n"                    // thiếu đường dẫn
        "folder=,2,3,C:/a\n"             // thiếu phần sắp xếp
        "open=1,1,\n"                    // đường dẫn rỗng
        "folder=mdf,2,9,C:/b\n"
        "folder=naf,1,10,C:/b\n"         // trùng khoá: giữ dòng đầu
        "junk\n");
    REQUIRE(r.items.size() == 1);
    CHECK(r.items[0].path == Path("C:/b"));
    CHECK(r.items[0].sort.column == SortColumn::Modified);
    CHECK(r.items[0].sort.descending && r.items[0].sort.directoriesFirst);
    CHECK(r.items[0].opens == 2);
    CHECK(r.clock == 10);
}

// ----- workspaces.txt -----

TEST(Persist_WorkspacesRoundTrip) {
    WorkspaceStore w;
    const uint64_t a = w.Add("Dự án, chính", {{PaneSide::Left, Path("C:/a"), true}, {PaneSide::Right, Path("D:/b"), true}});
    const uint64_t b = w.Add("Line\nbreak", {});
    w.Find(b)->enabled = false;

    const WorkspaceStore r = ParseWorkspaces(SerializeWorkspaces(w));
    CHECK(r.nextId == w.nextId);
    REQUIRE(r.items.size() == 2);
    CHECK(r.Find(a)->name == "Dự án, chính");
    CHECK(r.Find(a)->tabs.size() == 2);
    CHECK(r.Find(a)->tabs[1].side == PaneSide::Right);
    CHECK(r.Find(b)->name == "Line break");   // xuống dòng trong tên không làm hỏng file
    CHECK(!r.Find(b)->enabled);
}

TEST(Persist_WorkspacesSkipBrokenEntries) {
    const WorkspaceStore r = ParseWorkspaces(
        "tab=L,1,C:/orphan\n"          // tab không thuộc workspace nào
        "workspace=0,1,bad id\n"
        "tab=L,1,C:/ignored\n"
        "workspace=7,1,ok\n"
        "tab=L,1,C:/kept\n"
        "workspace=7,1,duplicate\n"
        "tab=L,1,C:/ignored2\n");
    REQUIRE(r.items.size() == 1);
    CHECK(r.items[0].id == 7);
    REQUIRE(r.items[0].tabs.size() == 1);
    CHECK(r.items[0].tabs[0].path == Path("C:/kept"));
    CHECK(r.nextId == 8);
}

// ----- Gần đây -----

TEST(Recent_TypeList) {
    CHECK(ParseTypeList(".tmp; log, *.INI\n.Ảnh") == std::vector<Utf8>({".tmp", ".log", ".ini", ".ảnh"}));
    CHECK(ParseTypeList("  ;; ").empty());
}

TEST(Recent_Filter) {
    FakeFileSystem fs;
    fs.SetCaseInsensitive(true);
    const std::vector<KnownPlace> all = {
        {"a", Path("C:/Docs/a.txt"), false},  {"b", Path("C:/Temp/b.txt"), false}, {"c", Path("C:/Docs/c.LOG"), false},
        {"d", Path("C:/Docs/D"), true},       {"e", Path("C:/Docs/e.md"), false},  {"f", Path("C:/Docs/f.md"), false},
    };
    RecentRules rules;
    rules.ignorePaths = {Path("c:/temp")};
    rules.ignoreTypes = "log";
    rules.hidden = {Path("C:/DOCS/E.md")};
    rules.maxCount = 10;
    auto names = [](const std::vector<KnownPlace>& v) {
        std::string s;
        for (const KnownPlace& k : v) s += k.name;
        return s;
    };
    CHECK(names(FilterRecent(all, rules, fs)) == "adf");
    rules.show = RecentShow::FoldersOnly;
    CHECK(names(FilterRecent(all, rules, fs)) == "d");
    rules.show = RecentShow::FilesOnly;
    rules.maxCount = 1;
    CHECK(names(FilterRecent(all, rules, fs)) == "a");
}
