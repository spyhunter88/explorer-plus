// Kiểm tra: mọi header core tự biên dịch được; Path, Expected, CancellationToken, DirectorySnapshot.

#include "IPlatform.h"
#include "JobQueue.h"
#include "TabManager.h"
#include "VirtualFS.h"

#include <string>

#include "TestHarness.h"

static std::string ParentOf(const char* p) {
    auto parent = Path(p).Parent();
    return parent ? parent->Str() : std::string("<none>");
}

TEST(Path_IsRoot) {
    CHECK(Path("/").IsRoot());
    CHECK(Path("C:/").IsRoot());
    CHECK(Path("//server/share/").IsRoot());
    CHECK(Path("//server/share").IsRoot());
    CHECK(!Path("C:/a").IsRoot());
    CHECK(!Path("relative").IsRoot());
}

TEST(Path_Parent) {
    CHECK(ParentOf("C:/a/b") == "C:/a");
    CHECK(ParentOf("C:/a/b/") == "C:/a");
    CHECK(ParentOf("C:/a") == "C:/");
    CHECK(ParentOf("C:/") == "<none>");
    CHECK(ParentOf("/Users/me") == "/Users");
    CHECK(ParentOf("/Users") == "/");
    CHECK(ParentOf("/") == "<none>");
    CHECK(ParentOf("//srv/share/x") == "//srv/share/");
    CHECK(ParentOf("//srv/share") == "<none>");
    CHECK(ParentOf("a/b") == "a");
    CHECK(ParentOf("a") == "<none>");
}

TEST(Path_FileNameAndJoin) {
    CHECK(Path("C:/a/b.txt").FileName() == "b.txt");
    CHECK(Path("C:/a/dir/").FileName() == "dir");
    CHECK(Path("C:/").FileName().empty());
    CHECK(Path("/").FileName().empty());
    CHECK(Path("//srv/share/x").FileName() == "x");
    CHECK(Path("/Users/tôi/Tài liệu").FileName() == "Tài liệu");

    CHECK(Path("C:/").Join("a").Str() == "C:/a");
    CHECK(Path("C:/a").Join("b").Str() == "C:/a/b");
    CHECK(Path("/").Join("Users").Str() == "/Users");
    CHECK(Path().Join("x").Str() == "x");
}

static Result<int> Half(int v) {
    if (v % 2 != 0) return MakeFsError(FsErrorCode::InvalidName, Path("odd"));
    return v / 2;
}

static Result<void> Nothing(bool fail) {
    if (fail) return MakeFsError(FsErrorCode::Cancelled);
    return {};
}

TEST(Expected_ValueAndError) {
    auto ok = Half(8);
    CHECK(ok.HasValue());
    CHECK(*ok == 4);

    auto err = Half(3);
    CHECK(!err);
    CHECK(err.Error().code == FsErrorCode::InvalidName);
    CHECK(err.Error().path.Str() == "odd");

    CHECK(Nothing(false).HasValue());
    auto v = Nothing(true);
    CHECK(!v && v.Error().code == FsErrorCode::Cancelled);
}

TEST(Cancellation_Token) {
    CancellationToken never;
    CHECK(!never.IsCancelled());

    CancellationSource src;
    CancellationToken token = src.Token();
    CHECK(!token.IsCancelled());
    src.Cancel();
    CHECK(token.IsCancelled());
}

TEST(Snapshot_Names) {
    DirectorySnapshot s;
    s.nameArena = "alpha.txtbeta";
    FileEntry a;
    a.nameOffset = 0;
    a.nameLength = 9;
    FileEntry b;
    b.nameOffset = 9;
    b.nameLength = 4;
    b.flags = EntryFlag_Directory;
    s.entries = {a, b};
    CHECK(s.Name(s.entries[0]) == "alpha.txt");
    CHECK(s.Name(s.entries[1]) == "beta");
    CHECK(s.entries[1].IsDirectory());
    CHECK(!s.entries[0].IsDirectory());
}
