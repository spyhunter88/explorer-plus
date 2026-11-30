// FileSearch: so khớp tên, độ sâu, file ẩn, tìm theo nội dung (kể cả vắt qua khối, UTF-16, nhị phân), huỷ.

#include "FileSearch.h"

#include <algorithm>
#include <string>

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"

namespace {

struct Collected {
    std::vector<SearchHit> hits;
    SearchProgress last;
    SearchEnd end = SearchEnd::Completed;

    bool Has(const char* path) const {
        return std::any_of(hits.begin(), hits.end(), [&](const SearchHit& h) { return h.path.Str() == path; });
    }
    const SearchHit* Find(const char* path) const {
        for (const SearchHit& h : hits)
            if (h.path.Str() == path) return &h;
        return nullptr;
    }
};

Collected Run(FakeFileSystem& fs, SearchOptions options, const CancellationToken& cancel = {}) {
    Collected c;
    c.end = RunFileSearch(fs, options, cancel, [&](std::vector<SearchHit>&& hits, const SearchProgress& p) {
        for (auto& h : hits) c.hits.push_back(std::move(h));
        c.last = p;
    });
    return c;
}

void BuildTree(FakeFileSystem& fs) {
    fs.AddDir("/a");
    fs.AddDir("/a/b");
    fs.AddDir("/a/b/c");
    fs.AddFile("/Report.TXT", 10);
    fs.AddFile("/a/report-2.md", 10);
    fs.AddFile("/a/b/notes.txt", 10);
    fs.AddFile("/a/b/c/deep report.txt", 10);
    fs.AddFile("/a/.secret report", 10, 0, EntryFlag_Hidden);
}

} // namespace

TEST(FileSearch_FoldCase) {
    std::string s = "ABC Đường ƠƯ ÀÉ Ẩ Ỹ Ж";
    FoldCaseUtf8(s);
    CHECK(s == "abc đường ơư àé ẩ ỹ ж");
}

TEST(FileSearch_MatchNamePattern) {
    CHECK(MatchNamePattern("Report.TXT", "report"));
    CHECK(MatchNamePattern("Report.TXT", "*.txt"));
    CHECK(!MatchNamePattern("Report.TXT", "*.md"));
    CHECK(MatchNamePattern("Report.TXT", "*.md; *.txt"));
    CHECK(MatchNamePattern("a1.log", "a?.log"));
    CHECK(!MatchNamePattern("a12.log", "a?.log"));
    CHECK(MatchNamePattern("Đề án.docx", "đề*"));
    CHECK(MatchNamePattern("ấ.txt", "?.txt"));   // '?' = một ký tự, không phải một byte
    CHECK(MatchNamePattern("anything", ""));
}

TEST(FileSearch_ByNameUnlimitedDepth) {
    FakeFileSystem fs;
    BuildTree(fs);
    SearchOptions o;
    o.roots = {Path("/")};
    o.namePattern = "report";
    const Collected c = Run(fs, o);
    CHECK(c.end == SearchEnd::Completed);
    CHECK(c.hits.size() == 3);
    CHECK(c.Has("/Report.TXT"));
    CHECK(c.Has("/a/report-2.md"));
    CHECK(c.Has("/a/b/c/deep report.txt"));
    CHECK(!c.Has("/a/.secret report"));   // ẩn
    // Duyệt theo chiều rộng: nông trước.
    CHECK(c.hits.front().path.Str() == "/Report.TXT");
    CHECK(c.Find("/a/b/c/deep report.txt")->depth == 3);
}

TEST(FileSearch_DepthLimit) {
    FakeFileSystem fs;
    BuildTree(fs);
    SearchOptions o;
    o.roots = {Path("/")};
    o.namePattern = "report";
    o.maxDepth = 0;
    CHECK(Run(fs, o).hits.size() == 1);
    o.maxDepth = 1;
    CHECK(Run(fs, o).hits.size() == 2);
    o.maxDepth = 2;
    CHECK(Run(fs, o).hits.size() == 2);
    o.maxDepth = 3;
    CHECK(Run(fs, o).hits.size() == 3);
}

TEST(FileSearch_HiddenAndFolders) {
    FakeFileSystem fs;
    BuildTree(fs);
    fs.AddDir("/reports");
    SearchOptions o;
    o.roots = {Path("/")};
    o.namePattern = "report";
    o.includeHidden = true;
    Collected c = Run(fs, o);
    CHECK(c.Has("/a/.secret report"));
    CHECK(c.Has("/reports"));
    CHECK(c.Find("/reports")->directory);
    o.includeFolders = false;
    c = Run(fs, o);
    CHECK(!c.Has("/reports"));
}

TEST(FileSearch_ByContent) {
    FakeFileSystem fs;
    fs.AddTextFile("/one.txt", "first line\nsecond line has Needle here\nthird");
    fs.AddTextFile("/two.txt", "nothing to see");
    fs.AddTextFile("/split.txt", "xxxxxxxxxxxxnee" "dlexxxx");   // khớp vắt qua khối 7 byte
    fs.AddTextFile("/bin.dat", std::string("abc\0needle", 10));
    fs.AddTextFile("/vn.txt", "Dòng một\nCÔNG VIỆC quan trọng");
    // UTF-16LE có BOM: "a needle"
    fs.AddTextFile("/u16.txt", std::string("\xFF\xFE" "a\0 \0n\0e\0e\0d\0l\0e\0", 18));
    fs.AddTextFile("/empty.txt", "");

    SearchOptions o;
    o.roots = {Path("/")};
    o.contentText = "needle";
    Collected c = Run(fs, o);
    CHECK(c.Has("/one.txt"));
    CHECK(c.Has("/split.txt"));
    CHECK(c.Has("/u16.txt"));
    CHECK(!c.Has("/two.txt"));
    CHECK(!c.Has("/bin.dat"));
    CHECK(c.Find("/one.txt")->line == 2);
    CHECK(c.Find("/one.txt")->snippet == "second line has Needle here");

    o.caseSensitive = true;
    c = Run(fs, o);
    CHECK(!c.Has("/one.txt"));
    CHECK(c.Has("/split.txt"));

    o.caseSensitive = false;
    o.contentText = "công việc";
    c = Run(fs, o);
    CHECK(c.hits.size() == 1 && c.Has("/vn.txt"));
    CHECK(c.Find("/vn.txt")->line == 2);

    // Tên + nội dung cùng lúc.
    o.contentText = "needle";
    o.namePattern = "*.dat;one*";
    c = Run(fs, o);
    CHECK(c.hits.size() == 1 && c.Has("/one.txt"));
}

TEST(FileSearch_LimitAndCancel) {
    FakeFileSystem fs;
    for (int i = 0; i < 20; ++i) fs.AddFile("/f" + std::to_string(i) + ".txt", 1);
    SearchOptions o;
    o.roots = {Path("/")};
    o.maxResults = 5;
    Collected c = Run(fs, o);
    CHECK(c.end == SearchEnd::LimitReached);
    CHECK(c.hits.size() == 5);

    CancellationSource source;
    source.Cancel();
    o.maxResults = 100;
    c = Run(fs, o, source.Token());
    CHECK(c.end == SearchEnd::Cancelled);
}

TEST(FileSearch_UnreadableFolderCounted) {
    FakeFileSystem fs;
    BuildTree(fs);
    fs.SetError("/a/b", FsErrorCode::AccessDenied);
    SearchOptions o;
    o.roots = {Path("/")};
    o.namePattern = "report";
    const Collected c = Run(fs, o);
    CHECK(c.hits.size() == 2);
    CHECK(c.last.errors == 1);
}

// File placeholder của cloud / điện thoại: tìm theo nội dung không được đọc (đọc = tải cả file về).
TEST(FileSearch_ByContentSkipsOfflineFiles) {
    FakeFileSystem fs;
    fs.AddTextFile("/local.txt", "a needle here");
    fs.AddTextFile("/phone.txt", "a needle here too", EntryFlag_Offline);
    SearchOptions o;
    o.roots = {Path("/")};
    o.contentText = "needle";
    Collected c = Run(fs, o);
    CHECK(c.Has("/local.txt"));
    CHECK(!c.Has("/phone.txt"));
    // Chỉ tìm theo tên thì file placeholder vẫn hiện (không cần đọc nội dung).
    o.contentText.clear();
    o.namePattern = "phone";
    c = Run(fs, o);
    CHECK(c.Has("/phone.txt"));
}