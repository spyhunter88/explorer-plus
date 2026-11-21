// MacFileSystem trên hệ thống file thật (thư mục tạm).
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <string>

#include "FileSearch.h"
#include "TestHarness.h"
#include "macos/MacFileSystem.h"
#include "macos/MacUtil.h"
#include "macos/TempDir.h"

namespace {

const FileEntry* Find(const DirectorySnapshot& s, std::string_view name) {
    for (const FileEntry& e : s.entries)
        if (s.Name(e) == name) return &e;
    return nullptr;
}

} // namespace

TEST(MacFs_EnumerateBasics) {
    TempDir t;
    REQUIRE(!t.path().Empty());
    t.MakeDir("sub");
    t.WriteFile("a.txt", 10);
    t.WriteFile(".hidden", 1);
    t.MakeDir("Tool.app");
    t.WriteFile("caf\xC3\xA9.txt", 3);
    REQUIRE(symlink("sub", (t / "link").Str().c_str()) == 0);

    MacFileSystem fs;
    auto snap = fs.Enumerate(t.path(), CancellationToken{});
    REQUIRE(snap);
    CHECK(snap->entries.size() == 6);
    const FileEntry* a = Find(*snap, "a.txt");
    REQUIRE(a);
    CHECK(a->size == 10);
    CHECK(!a->IsDirectory());
    CHECK(a->modifiedTime > 0);
    CHECK(a->sortKeyLength > 0);
    const FileEntry* sub = Find(*snap, "sub");
    REQUIRE(sub);
    CHECK(sub->IsDirectory());
    const FileEntry* hidden = Find(*snap, ".hidden");
    REQUIRE(hidden);
    CHECK(hidden->IsHidden());
    // Bundle hiện như file (như Finder), có cờ Package.
    const FileEntry* app = Find(*snap, "Tool.app");
    REQUIRE(app);
    CHECK(!app->IsDirectory());
    CHECK((app->flags & EntryFlag_Package) != 0);
    // Symlink tới thư mục: liên kết (Core không đi vào khi copy / xoá) nhưng mở được như thư mục.
    const FileEntry* link = Find(*snap, "link");
    REQUIRE(link);
    CHECK((link->flags & EntryFlag_Symlink) != 0);
    CHECK(link->IsDirectory());
    CHECK(Find(*snap, "caf\xC3\xA9.txt") != nullptr);
}

TEST(MacFs_EnumerateErrors) {
    TempDir t;
    MacFileSystem fs;
    auto missing = fs.Enumerate(t / "nope", CancellationToken{});
    CHECK(!missing && missing.Error().code == FsErrorCode::NotFound);
    t.WriteFile("file", 1);
    auto notDir = fs.Enumerate(t / "file", CancellationToken{});
    CHECK(!notDir && notDir.Error().code == FsErrorCode::NotFound);   // ENOTDIR
    auto stat = fs.Stat(t / "nope");
    CHECK(!stat && stat.Error().code == FsErrorCode::NotFound);
}

TEST(MacFs_CopyMoveRenameMakeDirectory) {
    TempDir t;
    MacFileSystem fs;
    t.WriteFile("src.bin", 300000, 'q');
    RecordingSink sink;
    REQUIRE(fs.Copy(t / "src.bin", t / "dst.bin", CopyOptions{}, sink, CancellationToken{}));
    CHECK(t.SizeOf("dst.bin") == 300000);
    CHECK(sink.lastDone == 300000);

    // Đích đã có, không ghi đè → AlreadyExists; ghi đè → thay thế.
    t.WriteFile("small.bin", 5);
    auto exists = fs.Copy(t / "small.bin", t / "dst.bin", CopyOptions{}, sink, CancellationToken{});
    CHECK(!exists && exists.Error().code == FsErrorCode::AlreadyExists);
    CopyOptions overwrite;
    overwrite.overwrite = true;
    REQUIRE(fs.Copy(t / "small.bin", t / "dst.bin", overwrite, sink, CancellationToken{}));
    CHECK(t.SizeOf("dst.bin") == 5);

    REQUIRE(fs.MakeDirectory(t / "dir"));
    auto again = fs.MakeDirectory(t / "dir");
    CHECK(!again && again.Error().code == FsErrorCode::AlreadyExists);

    REQUIRE(fs.Move(t / "dst.bin", t / "dir/moved.bin", MoveOptions{}, sink, CancellationToken{}));
    CHECK(!t.Exists("dst.bin"));
    CHECK(t.Exists("dir/moved.bin"));
    auto moveOnto = fs.Move(t / "src.bin", t / "dir/moved.bin", MoveOptions{}, sink, CancellationToken{});
    CHECK(!moveOnto && moveOnto.Error().code == FsErrorCode::AlreadyExists);

    REQUIRE(fs.Rename(t / "dir/moved.bin", "renamed.bin"));
    CHECK(t.Exists("dir/renamed.bin"));
    t.WriteFile("dir/other.bin", 1);
    auto clash = fs.Rename(t / "dir/renamed.bin", "other.bin");
    CHECK(!clash && clash.Error().code == FsErrorCode::AlreadyExists);
    auto bad = fs.Rename(t / "dir/renamed.bin", "a/b");
    CHECK(!bad && bad.Error().code == FsErrorCode::InvalidName);
    // Chỉ đổi hoa / thường trên volume không phân biệt hoa thường: phải được.
    REQUIRE(fs.Rename(t / "dir/renamed.bin", "Renamed.bin"));
    auto snap = fs.Enumerate(t / "dir", CancellationToken{});
    REQUIRE(snap);
    CHECK(Find(*snap, "Renamed.bin") != nullptr || Find(*snap, "renamed.bin") != nullptr);
}

TEST(MacFs_CopyPackageAndCancel) {
    TempDir t;
    MacFileSystem fs;
    t.MakeDir("Thing.app");
    t.MakeDir("Thing.app/Contents");
    t.WriteFile("Thing.app/Contents/Info.plist", 64);
    RecordingSink sink;
    REQUIRE(fs.Copy(t / "Thing.app", t / "Copy.app", CopyOptions{}, sink, CancellationToken{}));
    CHECK(t.SizeOf("Copy.app/Contents/Info.plist") == 64);

    // Thư mục thường không phải bundle: Copy không nhận (JobQueue tự duyệt cây).
    t.MakeDir("plain");
    auto dir = fs.Copy(t / "plain", t / "plain2", CopyOptions{}, sink, CancellationToken{});
    CHECK(!dir && dir.Error().code == FsErrorCode::NotSupported);

    // Huỷ ngay ở lần báo tiến độ đầu: không còn file đích ghi dở.
    t.WriteFile("big.bin", 64 << 20);
    CancellationSource cancel;
    RecordingSink cancelling(&cancel);
    CopyOptions noClone;
    noClone.preferClone = false;   // clone tức thì, không có tiến độ để huỷ
    auto r = fs.Copy(t / "big.bin", t / "big2.bin", noClone, cancelling, cancel.Token());
    if (!r) {
        CHECK(r.Error().code == FsErrorCode::Cancelled);
        CHECK(!t.Exists("big2.bin"));
    }
}

TEST(MacFs_DeleteDoesNotFollowSymlink) {
    TempDir t;
    MacFileSystem fs;
    t.MakeDir("keep");
    t.WriteFile("keep/important.txt", 4);
    t.MakeDir("doomed");
    t.WriteFile("doomed/x.txt", 1);
    REQUIRE(symlink((t / "keep").Str().c_str(), (t / "doomed/link").Str().c_str()) == 0);
    REQUIRE(fs.Delete(t / "doomed", CancellationToken{}));
    CHECK(!t.Exists("doomed"));
    CHECK(t.Exists("keep/important.txt"));
}

TEST(MacFs_CopyLink) {
    TempDir t;
    MacFileSystem fs;
    t.MakeDir("target");
    REQUIRE(symlink("target", (t / "link").Str().c_str()) == 0);
    REQUIRE(fs.CopyLink(t / "link", t / "link2"));
    char buf[256] = {};
    CHECK(readlink((t / "link2").Str().c_str(), buf, sizeof(buf) - 1) > 0);
    CHECK(std::string(buf) == "target");
    auto again = fs.CopyLink(t / "link", t / "link2");
    CHECK(!again && again.Error().code == FsErrorCode::AlreadyExists);
}

TEST(MacFs_GetVolumeAndReadContent) {
    TempDir t;
    MacFileSystem fs;
    auto v = fs.GetVolume(t.path());
    REQUIRE(v);
    CHECK(!v->physicalId.empty());
    CHECK(v->totalBytes > 0);
    auto root = fs.GetVolume(Path("/"));
    REQUIRE(root);
    CHECK(root->supportsClone);   // volume hệ thống luôn là APFS trên macOS 13+

    t.WriteFile("text.txt", 1000, 'z');
    std::string got;
    REQUIRE(fs.ReadContent(t / "text.txt", 100, [&](std::string_view chunk) {
        got.append(chunk);
        return true;
    }, CancellationToken{}));
    CHECK(got.size() == 100);
}

TEST(MacFs_ComputerVirtualFolder) {
    MacFileSystem fs;
    auto snap = fs.Enumerate(macos::ComputerPath(), CancellationToken{});
    REQUIRE(snap);
    bool hasRoot = false;
    for (const FileEntry& e : snap->entries) {
        CHECK(e.IsDirectory());
        if (snap->Name(e) == "/") hasRoot = true;
    }
    CHECK(hasRoot);
    auto st = fs.Stat(macos::ComputerPath());
    CHECK(st && (st->flags & EntryFlag_Directory));
}

TEST(MacFs_FileSearch) {
    TempDir t;
    t.MakeDir("deep");
    t.WriteFile("deep/needle.txt", 0);
    t.WriteFile("other.md", 0);
    MacFileSystem fs;
    SearchOptions o;
    o.roots = {t.path()};
    o.namePattern = "NEEDLE";
    std::vector<SearchHit> hits;
    RunFileSearch(fs, o, CancellationToken{}, [&](std::vector<SearchHit>&& batch, const SearchProgress&) {
        for (auto& h : batch) hits.push_back(std::move(h));
    });
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].path.FileName() == "needle.txt");
}
