// Kiểm tra Tìm nhanh (Ctrl+F): core/QuickMatch, core/persist/FileUsage (usage.txt), SearchOptions::nameFilter.
#include <string>
#include "FileSearch.h"
#include "QuickMatch.h"
#include "persist/FileUsage.h"
#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"
namespace {
constexpr int64_t kDay = 24 * 60 * 60;
constexpr int64_t kNow = 1'800'000'000;
}
// ----- QuickMatch -----
TEST(Quick_EmptyQueryMatchesEverything) {
    CHECK(QuickMatchScore("abc.txt", "") == 0);
    CHECK(QuickMatchScore("abc.txt", "   ") == 0);
}
TEST(Quick_AllTokensMustMatch) {
    CHECK(QuickMatchScore("bao cao thang 5.xlsx", "cao 5").has_value());
    CHECK(QuickMatchScore("bao cao thang 5.xlsx", "thang").has_value());
    CHECK(!QuickMatchScore("bao cao thang 5.xlsx", "cao 6").has_value());
    CHECK(!QuickMatchScore("report.pdf", "invoice").has_value());
}
TEST(Quick_RanksExactThenPrefixThenWordStartThenMiddle) {
    const int exact = *QuickMatchScore("report.pdf", "report");
    const int prefix = *QuickMatchScore("reports.pdf", "report");
    const int word = *QuickMatchScore("q1-report.pdf", "report");
    const int middle = *QuickMatchScore("q1report.pdf", "report");
    CHECK(exact > prefix);
    CHECK(prefix > word);
    CHECK(word > middle);
}
TEST(Quick_ShorterNameWinsTie) {
    CHECK(*QuickMatchScore("note a.txt", "note") > *QuickMatchScore("note about everything.txt", "note"));
}
TEST(Quick_LongestToken) {
    CHECK(LongestQueryToken("  ab  hello x ") == "hello");
    CHECK(LongestQueryToken("   ").empty());
}
// ----- usage.txt -----
TEST(Usage_NoteOpenCountsAndUpdatesPath) {
    FileUsage u;
    u.NoteOpen(Path("C:/a/Report.pdf"), "c:/a/report.pdf", kNow - 10);
    u.NoteOpen(Path("C:/A/report.PDF"), "c:/a/report.pdf", kNow);
    REQUIRE(u.items.size() == 1);
    CHECK(u.items[0].opens == 2);
    CHECK(u.items[0].lastUsed == kNow);
    CHECK(u.items[0].path == Path("C:/A/report.PDF"));
    u.NoteOpen(Path(), "x", kNow);   // bỏ qua
    u.NoteOpen(Path("C:/b"), "", kNow);
    CHECK(u.items.size() == 1);
}
TEST(Usage_FrecencyPrefersRecentOverOld) {
    FileUsage u;
    u.NoteOpen(Path("C:/old.txt"), "old", kNow - 200 * kDay, 30);   // 30 × 10
    u.NoteOpen(Path("C:/new.txt"), "new", kNow - kDay, 5);          // 5 × 100
    u.NoteOpen(Path("C:/mid.txt"), "mid", kNow - 20 * kDay, 2);     // 2 × 50
    const auto ranked = RankByFrecency(u, kNow, 10);
    REQUIRE(ranked.size() == 3);
    CHECK(ranked[0]->key == "new");
    CHECK(ranked[1]->key == "old");
    CHECK(ranked[2]->key == "mid");
    CHECK(RankByFrecency(u, kNow, 1).size() == 1);
}
TEST(Usage_RemoveAndPrune) {
    FileUsage u;
    for (int i = 0; i < 10; ++i)
        u.NoteOpen(Path("C:/f" + std::to_string(i)), "f" + std::to_string(i), kNow, static_cast<uint32_t>(i + 1));
    CHECK(u.Remove("f0"));
    CHECK(!u.Remove("f0"));
    u.Prune(kNow, 3);
    REQUIRE(u.items.size() == 3);
    CHECK(u.items[0].key == "f7" && u.items[1].key == "f8" && u.items[2].key == "f9");   // thứ tự gốc giữ nguyên
}
TEST(Usage_RoundTripSkipsJunkAndDuplicates) {
    FileUsage u;
    u.NoteOpen(Path("C:/Dự án/a,b.txt"), "k1", kNow, 3);
    u.NoteOpen(Path("//srv/share/x.doc"), "k2", kNow - 5, 1);
    const std::string text = SerializeFileUsage(u) + "file=junk\nfile=0,5,C:/zero.txt\nfile=9,9,C:/Dự án/a,b.txt\nother=1\n";
    const FileUsage r = ParseFileUsage(text);
    REQUIRE(r.items.size() == 2);
    CHECK(r.items[0].path == Path("C:/Dự án/a,b.txt") && r.items[0].opens == 3 && r.items[0].lastUsed == kNow);
    CHECK(r.items[1].path == Path("//srv/share/x.doc") && r.items[1].lastUsed == kNow - 5);
    CHECK(r.items[0].key == DefaultPathKey(r.items[0].path));
}
// ----- SearchOptions::nameFilter -----
TEST(Quick_SearchNameFilter) {
    FakeFileSystem fs;
    fs.AddDir("/root");
    fs.AddFile("/root/alpha.txt", 1);
    fs.AddFile("/root/beta.txt", 1);
    fs.AddDir("/root/sub");
    fs.AddFile("/root/sub/alphabet.md", 1);
    SearchOptions o;
    o.roots = {Path("/root")};
    o.nameFilter = [](std::string_view name) { return name.find("alpha") != std::string_view::npos; };
    std::vector<SearchHit> hits;
    CancellationSource cancel;
    RunFileSearch(fs, o, cancel.Token(), [&](std::vector<SearchHit>&& h, const SearchProgress&) {
        for (auto& x : h) hits.push_back(std::move(x));
    });
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].path == Path("/root/alpha.txt"));
    CHECK(hits[1].path == Path("/root/sub/alphabet.md"));
}
