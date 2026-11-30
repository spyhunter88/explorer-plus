// PaneSearch (ô tìm kiếm của panel): so khớp theo từ, độ sâu, file ẩn, lọc theo loại, huỷ / thay lần tìm.
#include "PaneSearch.h"

#include <algorithm>
#include <chrono>
#include <string>

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"
#include "fakes/QueueAppHost.h"
#include "persist/SharedSettings.h"

namespace {

using namespace std::chrono_literals;

// Khoá tìm kiếm giả: chỉ gập chữ hoa ASCII / Latin (platform thật còn bỏ dấu).
Utf8 TestKey(std::string_view s) {
    std::string out(s);
    FoldCaseUtf8(out);
    return out;
}

void BuildTree(FakeFileSystem& fs) {
    fs.AddDir("/a");
    fs.AddDir("/a/b");
    fs.AddDir("/a/b/c");
    fs.AddDir("/a/Report Archive");
    fs.AddFile("/Report.PDF", 10);
    fs.AddFile("/Monthly report.docx", 10);
    fs.AddFile("/a/report-2.pdf", 10);
    fs.AddFile("/a/b/notes.txt", 10);
    fs.AddFile("/a/b/c/deep report.txt", 10);
    fs.AddFile("/a/.hidden report.pdf", 10, 0, EntryFlag_Hidden);
    fs.AddFile("/a/report", 10);   // không có đuôi
}

struct Fixture {
    FakeFileSystem fs;
    QueueAppHost   host;
    PaneSearch     search;
    int            changes = 0;

    Fixture()
        : search(host, [this] { return std::shared_ptr<IFileSystem>(&fs, [](IFileSystem*) {}); }, TestKey) {
        BuildTree(fs);
        search.SetOnChanged([this] { ++changes; });
    }
    ~Fixture() { search.Shutdown(); }

    PaneSearch::Params Params(const char* query, int depth = PaneSearch::kDefaultDepth) {
        PaneSearch::Params p;
        p.root = Path("/");
        p.query = query;
        p.maxDepth = depth;
        p.delayMs = 0;
        return p;
    }
    bool Run(PaneSearch::Params p) {
        search.Start(std::move(p));
        return host.PumpUntil([&] { return !search.Running(); });
    }
    bool Has(const char* path) const {
        const auto& hits = search.Hits();
        return std::any_of(search.Order().begin(), search.Order().end(),
                           [&](uint32_t i) { return hits[i].path.Str() == path; });
    }
};

} // namespace

TEST(PaneSearch_FileExtensionKey) {
    CHECK(FileExtensionKey("Báo Cáo.PDF") == "pdf");
    CHECK(FileExtensionKey("archive.tar.GZ") == "gz");
    CHECK(FileExtensionKey("Makefile").empty());
    CHECK(FileExtensionKey(".bashrc").empty());
    CHECK(FileExtensionKey("a.").empty());
}

TEST(PaneSearch_CaseInsensitiveAllWords) {
    Fixture f;
    REQUIRE(f.Run(f.Params("REPORT")));
    CHECK(f.search.Active());
    CHECK(f.search.End() == SearchEnd::Completed);
    CHECK(f.Has("/Report.PDF"));
    CHECK(f.Has("/Monthly report.docx"));
    CHECK(f.Has("/a/Report Archive"));   // thư mục khớp tên cũng là kết quả
    CHECK(!f.Has("/a/b/notes.txt"));
    CHECK(f.changes > 0);

    REQUIRE(f.Run(f.Params("monthly REP")));   // mọi từ phải có trong tên, không cần đúng thứ tự
    CHECK(f.search.Hits().size() == 1);
    CHECK(f.Has("/Monthly report.docx"));
}

TEST(PaneSearch_DepthAndHidden) {
    Fixture f;
    REQUIRE(f.Run(f.Params("report", 1)));   // gốc + 1 cấp thư mục con
    CHECK(f.Has("/a/report-2.pdf"));
    CHECK(!f.Has("/a/b/c/deep report.txt"));
    CHECK(!f.Has("/a/.hidden report.pdf"));   // file ẩn: chỉ khi includeHidden

    REQUIRE(f.Run(f.Params("report", 0)));    // chỉ thư mục hiện tại
    CHECK(f.Has("/Report.PDF"));
    CHECK(!f.Has("/a/report-2.pdf"));

    auto p = f.Params("report", -1);          // mọi cấp
    p.includeHidden = true;
    REQUIRE(f.Run(std::move(p)));
    CHECK(f.Has("/a/b/c/deep report.txt"));
    CHECK(f.Has("/a/.hidden report.pdf"));
}

TEST(PaneSearch_TypeFilterAndExtensions) {
    Fixture f;
    REQUIRE(f.Run(f.Params("report", -1)));
    CHECK(f.search.FolderCount() == 1);
    CHECK(f.search.FileCount() == 5);
    const auto exts = f.search.Extensions();
    REQUIRE(exts.size() == 4);
    CHECK(exts[0].extension == "pdf" && exts[0].count == 2);   // nhiều nhất trước
    CHECK(exts[1].extension.empty() && exts[1].count == 1);    // bằng nhau: theo tên ("" trước "docx")
    CHECK(exts[2].extension == "docx");
    CHECK(exts[3].extension == "txt");

    f.search.SetTypeFilter(SearchTypeFilter::Extension("pdf"));
    CHECK(f.search.Order().size() == 2);
    CHECK(f.Has("/Report.PDF"));
    CHECK(f.Has("/a/report-2.pdf"));

    f.search.SetTypeFilter(SearchTypeFilter::Folders());
    CHECK(f.search.Order().size() == 1);
    CHECK(f.Has("/a/Report Archive"));

    f.search.SetTypeFilter(SearchTypeFilter::Extension(""));
    CHECK(f.search.Order().size() == 1);
    CHECK(f.Has("/a/report"));

    // Gõ tiếp: bộ lọc giữ nguyên, áp dụng cho kết quả mới.
    f.search.SetTypeFilter(SearchTypeFilter::Extension("pdf"));
    REQUIRE(f.Run(f.Params("report 2", -1)));
    CHECK(f.search.TypeFilter() == SearchTypeFilter::Extension("pdf"));
    CHECK(f.search.Order().size() == 1);
    CHECK(f.Has("/a/report-2.pdf"));

    f.search.SetTypeFilter(SearchTypeFilter::All());
    CHECK(f.search.Order().size() == f.search.Hits().size());
}

TEST(PaneSearch_EmptyQueryClears) {
    Fixture f;
    REQUIRE(f.Run(f.Params("report")));
    CHECK(!f.search.Hits().empty());
    f.search.SetTypeFilter(SearchTypeFilter::Folders());
    f.search.Start(f.Params("   "));
    CHECK(!f.search.Active());
    CHECK(!f.search.Running());
    CHECK(f.search.Hits().empty());
    CHECK(f.search.TypeFilter() == SearchTypeFilter::All());
}

TEST(PaneSearch_NewQueryReplacesRunningSearch) {
    Fixture f;
    f.fs.SetDelay("/a", 300ms);
    f.search.Start(f.Params("report", -1));
    f.host.PumpFor(50ms);
    REQUIRE(f.Run(f.Params("notes", -1)));   // lần trước bị huỷ; kết quả cũ không lẫn vào
    for (const SearchHit& h : f.search.Hits()) CHECK(h.path.Str() == "/a/b/notes.txt");
    CHECK(f.search.Hits().size() == 1);
    f.host.PumpFor(50ms);
    CHECK(f.search.Hits().size() == 1);
}

TEST(PaneSearch_DestroyWhileRunning) {
    FakeFileSystem fs;
    BuildTree(fs);
    fs.SetDelay("/a", 200ms);
    QueueAppHost host;
    {
        PaneSearch search(host, [&] { return std::shared_ptr<IFileSystem>(&fs, [](IFileSystem*) {}); }, TestKey);
        PaneSearch::Params p;
        p.root = Path("/");
        p.query = "report";
        p.delayMs = 0;
        search.Start(std::move(p));
    }   // huỷ: luồng bị huỷ và join
    host.PumpFor(20ms);   // task còn trong hàng đợi không được chạm vào đối tượng đã huỷ
}

TEST(PaneSearch_SearchDepthSetting) {
    CHECK(SharedSettings{}.searchDepth == PaneSearch::kDefaultDepth);
    SharedSettings s;
    s.searchDepth = -1;
    CHECK(ParseSharedSettings(SerializeSharedSettings(s)).searchDepth == -1);
    s.searchDepth = 5;
    CHECK(ParseSharedSettings(SerializeSharedSettings(s)).searchDepth == 5);
    CHECK(ParseSharedSettings("searchDepth=-7\n").searchDepth == -1);
    CHECK(ParseSharedSettings("searchDepth=1000\n").searchDepth == 99);
    CHECK(ParseSharedSettings("").searchDepth == 3);
}
