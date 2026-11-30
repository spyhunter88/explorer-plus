// Tiện ích platform/macos: mã lỗi, khoá so sánh / sắp xếp, thư mục ảo, nhóm icon.
#include <cerrno>
#include <string>

#include "TestHarness.h"
#include "macos/MacUtil.h"

using namespace macos;

TEST(MacUtil_MapErrno) {
    CHECK(MapErrno(ENOENT) == FsErrorCode::NotFound);
    CHECK(MapErrno(EACCES) == FsErrorCode::AccessDenied);
    CHECK(MapErrno(EPERM) == FsErrorCode::AccessDenied);
    CHECK(MapErrno(EEXIST) == FsErrorCode::AlreadyExists);
    CHECK(MapErrno(ENOSPC) == FsErrorCode::DiskFull);
    CHECK(MapErrno(ENAMETOOLONG) == FsErrorCode::PathTooLong);
    CHECK(MapErrno(EXDEV) == FsErrorCode::NotSupported);
    CHECK(MapErrno(EBUSY) == FsErrorCode::InUse);
    const FsError e = MakeErrnoError(ENOENT, Path("/nope"));
    CHECK(e.nativeCode == ENOENT);
    CHECK(!e.nativeMessage.empty());
    CHECK(e.path == Path("/nope"));
}

TEST(MacUtil_PathKey) {
    CHECK(PathKeyOf(Path("/Users/A/Docs/")) == PathKeyOf(Path("/users/a/docs")));
    CHECK(PathKeyOf(Path("/")) == "/");
    // NFC ("é" một điểm mã) và NFD ("e" + dấu) là cùng một tên trên APFS / HFS+.
    CHECK(PathKeyOf(Path("/tmp/caf\xC3\xA9")) == PathKeyOf(Path("/tmp/cafe\xCC\x81")));
    CHECK(PathKeyOf(Path("/tmp/\xC3\x89T\xC3\x89")) == PathKeyOf(Path("/tmp/\xC3\xA9t\xC3\xA9")));   // ÉTÉ / été
    CHECK(PathKeyOf(Path("/a/b")) != PathKeyOf(Path("/a/c")));
}

TEST(MacUtil_SortKeyNaturalAndCaseInsensitive) {
    CHECK(SortKeyFor("file2") < SortKeyFor("file10"));
    CHECK(SortKeyFor("File2") < SortKeyFor("file10"));
    CHECK(SortKeyFor("a") < SortKeyFor("B"));
    CHECK(SortKeyFor("B") < SortKeyFor("c"));
    CHECK(SortKeyFor("img007") < SortKeyFor("img8"));   // số 0 ở đầu không tính
    CHECK(SortKeyFor("x") < SortKeyFor("x1"));
    // Dấu chỉ phân biệt khi phần còn lại giống nhau: "é" đứng sát "e", trước "f".
    CHECK(SortKeyFor("e") < SortKeyFor("\xC3\xA9"));
    CHECK(SortKeyFor("\xC3\xA9") < SortKeyFor("f"));
    CHECK(SortKeyFor("abc").find('\0') != std::string::npos);   // hai tầng khoá
}

TEST(MacUtil_VirtualPaths) {
    CHECK(IsComputer(ComputerPath()));
    CHECK(IsVirtual(ComputerPath()));
    CHECK(!ComputerPath().Parent());
    const Path tag = TagPath("Work/Home 50%");
    CHECK(IsTagPath(tag));
    CHECK(TagOfPath(tag) == "Work/Home 50%");
    CHECK(!tag.Parent());   // không có '/': Core không coi là có thư mục cha
    CHECK(TagOfPath(Path("/Users")).empty());
    CHECK(ChildPath(ComputerPath(), "/Volumes/USB") == Path("/Volumes/USB"));
    CHECK(ChildPath(Path("/Users"), "a") == Path("/Users/a"));
}

TEST(MacUtil_PackagesAndIconClass) {
    CHECK(IsPackageName("Safari.app"));
    CHECK(IsPackageName("Thing.FRAMEWORK"));
    CHECK(IsPackageName("Photos Library.photoslibrary"));
    CHECK(!IsPackageName("photos"));
    CHECK(!IsPackageName(".app"));
    CHECK(IconClassFor("Safari.app", true, true) == kIconClassOwn);
    CHECK(IconClassFor("Downloads", true, false) == kIconClassOwn);
    CHECK(IconClassFor("src", true, false) == kIconClassFolder);
    CHECK(IconClassFor("Makefile", false, false) == kIconClassNoExtension);
    CHECK(IconClassFor("a.PDF", false, false) == IconClassFor("b.pdf", false, false));
    CHECK(IconClassFor("a.pdf", false, false) != IconClassFor("a.txt", false, false));
    CHECK(IconClassFor("a.pdf", false, false) > kIconClassNoExtension);
}

TEST(MacUtil_TimespecConversion) {
    struct timespec ts{};
    ts.tv_sec = 1;
    ts.tv_nsec = 500;
    CHECK(TimespecToUnix100ns(ts) == 10000005);
}

TEST(MacUtil_SearchKey) {
    CHECK(SearchKey("Báo Cáo THÁNG 5.xlsx") == "bao cao thang 5.xlsx");
    CHECK(SearchKey("Đường Ưu Ơn") == "duong uu on");
    CHECK(SearchKey("README.md") == "readme.md");
    CHECK(SearchKey("Ba\xCC\x81o") == SearchKey("B\xC3\xA1o"));   // NFD (tên trên HFS+) = NFC
    const Utf8 han = SearchKey("한국어 문서");
    CHECK(han == "한국어 문서");
    CHECK(han.find(SearchKey("하")) == Utf8::npos);   // không khớp nửa âm tiết
    CHECK(SearchKey("がぱ") == "がぱ");
    CHECK(SearchKey("がっこう").find(SearchKey("か")) == Utf8::npos);
    CHECK(SearchKey("ДОКУМЕНТ") == "документ");
}