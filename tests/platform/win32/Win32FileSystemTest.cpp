// Win32FileSystem trên hệ thống file thật (thư mục tạm).
// Trash / TrashMany đưa file vào Thùng rác thật của người dùng: chỉ có test tuỳ chọn (Win32Fs_TrashManyOptIn).

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "VirtualFS.h"
#include "win32/Win32FileSystem.h"

#include "TestHarness.h"
#include "win32/TempDir.h"

namespace {

const FileEntry* FindEntry(const DirectorySnapshot& s, std::string_view name) {
    for (const auto& e : s.entries)
        if (s.Name(e) == name) return &e;
    return nullptr;
}

} // namespace

TEST(Win32Fs_EnumerateBasics) {
    TempDir t;
    t.WriteFile("file10.txt", 10);
    t.WriteFile("file2.txt", 2);
    t.WriteFile("Tài liệu.txt", 5);
    t.WriteFile(".hide", 1);
    SetFileAttributesW(win32::ToNativePath(t / ".hide").c_str(), FILE_ATTRIBUTE_HIDDEN);
    t.MakeDir("Sub");

    Win32FileSystem fs;
    auto r = fs.Enumerate(t.path(), CancellationToken{});
    REQUIRE(r.HasValue());
    const DirectorySnapshot& s = r.Value();
    CHECK(s.entries.size() == 5);
    CHECK(!s.partialError.has_value());

    const FileEntry* f10 = FindEntry(s, "file10.txt");
    const FileEntry* f2 = FindEntry(s, "file2.txt");
    const FileEntry* vn = FindEntry(s, "Tài liệu.txt");
    const FileEntry* hidden = FindEntry(s, ".hide");
    const FileEntry* sub = FindEntry(s, "Sub");
    REQUIRE(f10 && f2 && vn && hidden && sub);

    CHECK(f10->size == 10);
    CHECK(vn->size == 5);
    CHECK(sub->IsDirectory());
    CHECK(!f10->IsDirectory());
    CHECK(hidden->IsHidden());
    CHECK(!f10->IsHidden());
    CHECK(f10->modifiedTime > 16000000000000000LL);   // sau năm 2020
    CHECK(sub->iconClass == win32::kIconClassFolder);
    CHECK(f10->iconClass == f2->iconClass);
    CHECK(f10->iconClass > win32::kIconClassNoExtension);
    for (const auto& e : s.entries) CHECK(e.sortKeyLength > 0);

    // Sắp xếp bằng sort key của Windows: số so như số, thư mục trước, file ẩn bị lọc.
    std::vector<std::string> names;
    for (uint32_t i : BuildOrder(s, {}, {})) names.emplace_back(s.Name(s.entries[i]));
    CHECK(names == (std::vector<std::string>{"Sub", "file2.txt", "file10.txt", "Tài liệu.txt"}));
}

TEST(Win32Fs_EnumerateErrors) {
    TempDir t;
    t.WriteFile("plain.txt", 1);
    Win32FileSystem fs;

    auto missing = fs.Enumerate(t / "missing", CancellationToken{});
    REQUIRE(!missing);
    CHECK(missing.Error().code == FsErrorCode::NotFound);
    CHECK(missing.Error().path == t / "missing");

    auto file = fs.Enumerate(t / "plain.txt", CancellationToken{});
    REQUIRE(!file);
    CHECK(file.Error().code == FsErrorCode::InvalidName);

    auto empty = fs.Enumerate(t.path(), CancellationToken{});
    REQUIRE(empty.HasValue());
    CHECK(empty.Value().entries.size() == 1);
}

TEST(Win32Fs_LongPaths) {
    TempDir t;
    Win32FileSystem fs;
    const std::string segment(60, 'd');
    Path deep = t.path();
    for (int i = 0; i < 6; ++i) {
        deep = deep.Join(segment + std::to_string(i));
        REQUIRE(fs.MakeDirectory(deep).HasValue());
    }
    CHECK(deep.Str().size() > 360);

    t.WriteFile("small.txt", 42);
    RecordingSink sink;
    REQUIRE(fs.Copy(t / "small.txt", deep.Join("copied.txt"), {}, sink, CancellationToken{}).HasValue());

    auto listing = fs.Enumerate(deep, CancellationToken{});
    REQUIRE(listing.HasValue());
    REQUIRE(listing.Value().entries.size() == 1);
    CHECK(listing.Value().Name(listing.Value().entries[0]) == "copied.txt");

    auto st = fs.Stat(deep.Join("copied.txt"));
    REQUIRE(st.HasValue());
    CHECK(st->size == 42);
}

TEST(Win32Fs_CopyMoveRenameMakeDirectory) {
    TempDir t;
    t.WriteFile("a.txt", 1000);
    t.WriteFile("other.txt", 3);
    t.MakeDir("dir");
    t.MakeDir("dir2");
    Win32FileSystem fs;
    RecordingSink sink;

    REQUIRE(fs.Copy(t / "a.txt", t / "b.txt", {}, sink, CancellationToken{}).HasValue());
    CHECK(sink.calls > 0);
    CHECK(sink.lastDone == 1000);
    CHECK(fs.Stat(t / "b.txt")->size == 1000);

    auto again = fs.Copy(t / "a.txt", t / "b.txt", {}, sink, CancellationToken{});
    REQUIRE(!again);
    CHECK(again.Error().code == FsErrorCode::AlreadyExists);
    CHECK(again.Error().path == t / "b.txt");

    CopyOptions overwrite;
    overwrite.overwrite = true;
    CHECK(fs.Copy(t / "other.txt", t / "b.txt", overwrite, sink, CancellationToken{}).HasValue());
    CHECK(fs.Stat(t / "b.txt")->size == 3);

    auto ontoDir = fs.Copy(t / "a.txt", t / "dir", overwrite, sink, CancellationToken{});
    CHECK(!ontoDir && ontoDir.Error().code == FsErrorCode::AlreadyExists);
    auto dirSource = fs.Copy(t / "dir", t / "dir3", {}, sink, CancellationToken{});
    CHECK(!dirSource && dirSource.Error().code == FsErrorCode::NotSupported);

    // Move cùng volume: đổi chỗ cả thư mục.
    t.WriteFile("dir/inside.txt", 7);
    REQUIRE(fs.Move(t / "dir", t / "moved", {}, sink, CancellationToken{}).HasValue());
    CHECK(!t.Exists("dir"));
    CHECK(t.Exists("moved/inside.txt"));
    auto moveOnto = fs.Move(t / "moved", t / "dir2", {}, sink, CancellationToken{});
    CHECK(!moveOnto && moveOnto.Error().code == FsErrorCode::AlreadyExists);

    // Rename, kể cả tên tiếng Việt và đổi chỉ hoa/thường.
    REQUIRE(fs.Rename(t / "a.txt", "Đổi tên.txt").HasValue());
    CHECK(t.Exists("Đổi tên.txt"));
    REQUIRE(fs.Rename(t / "Đổi tên.txt", "ĐỔI TÊN.txt").HasValue());
    auto listing = fs.Enumerate(t.path(), CancellationToken{});
    REQUIRE(listing.HasValue());
    CHECK(FindEntry(listing.Value(), "ĐỔI TÊN.txt") != nullptr);
    auto bad = fs.Rename(t / "b.txt", "x/y");
    CHECK(!bad && bad.Error().code == FsErrorCode::InvalidName);

    // A trailing space/dot would create an item Explorer cannot delete (\\?\ keeps it).
    auto trailingSpace = fs.Rename(t / "b.txt", "Thư mục ");
    CHECK(!trailingSpace && trailingSpace.Error().code == FsErrorCode::InvalidName);
    auto trailingDot = fs.MakeDirectory(t / "folder.");
    CHECK(!trailingDot && trailingDot.Error().code == FsErrorCode::InvalidName);

    auto exists = fs.MakeDirectory(t / "dir2");
    CHECK(!exists && exists.Error().code == FsErrorCode::AlreadyExists);
}

TEST(Win32Fs_CopyCancelRemovesPartialFile) {
    TempDir t;
    t.WriteFile("big.bin", 32u << 20);
    Win32FileSystem fs;
    CancellationSource cancel;
    RecordingSink sink(&cancel);   // huỷ ngay ở lần báo tiến độ đầu tiên
    auto r = fs.Copy(t / "big.bin", t / "copy.bin", {}, sink, cancel.Token());
    REQUIRE(!r);
    CHECK(r.Error().code == FsErrorCode::Cancelled);
    CHECK(!t.Exists("copy.bin"));
}

TEST(Win32Fs_DeleteTreeWithReadOnlyFile) {
    TempDir t;
    t.MakeDir("tree");
    t.MakeDir("tree/sub");
    t.WriteFile("tree/sub/ro.txt", 3);
    SetFileAttributesW(win32::ToNativePath(t / "tree/sub/ro.txt").c_str(), FILE_ATTRIBUTE_READONLY);
    Win32FileSystem fs;
    REQUIRE(fs.Delete(t / "tree", CancellationToken{}).HasValue());
    CHECK(!t.Exists("tree"));

    auto missing = fs.Delete(t / "tree", CancellationToken{});
    CHECK(!missing && missing.Error().code == FsErrorCode::NotFound);
}

TEST(Win32Fs_DeleteDoesNotFollowJunction) {
    TempDir t;
    t.MakeDir("outside");
    t.WriteFile("outside/keep.txt", 1);
    t.MakeDir("tree");

    const std::wstring link = win32::ToShellPath(t / "tree/link");
    const std::wstring target = win32::ToShellPath(t / "outside");
    const std::wstring cmd = L"cmd /c mklink /J \"" + link + L"\" \"" + target + L"\" >nul 2>&1";
    if (_wsystem(cmd.c_str()) != 0 || !t.Exists("tree/link/keep.txt")) {
        std::printf("    (bỏ qua: không tạo được junction)\n");
        return;
    }

    Win32FileSystem fs;
    REQUIRE(fs.Delete(t / "tree", CancellationToken{}).HasValue());
    CHECK(!t.Exists("tree"));
    CHECK(t.Exists("outside/keep.txt"));   // nội dung đích của junction còn nguyên
}

namespace {

bool MakeJunction(const TempDir& t, const Utf8& link, const Utf8& target) {
    const std::wstring cmd = L"cmd /c mklink /J \"" + win32::ToShellPath(t / link) + L"\" \"" +
                             win32::ToShellPath(t / target) + L"\" >nul 2>&1";
    return _wsystem(cmd.c_str()) == 0 && t.Exists(link);
}

} // namespace

TEST(Win32Fs_EnumerateMarksJunctionOnly) {
    TempDir t;
    t.MakeDir("outside");
    t.MakeDir("tree");
    t.MakeDir("tree/plain");
    if (!MakeJunction(t, "tree/link", "outside")) {
        std::printf("    (bỏ qua: không tạo được junction)\n");
        return;
    }
    Win32FileSystem fs;
    auto snap = fs.Enumerate(t / "tree", CancellationToken{});
    REQUIRE(snap.HasValue());
    int links = 0, plain = 0;
    for (const FileEntry& e : snap->entries) {
        if (snap->Name(e) == "link") links += (e.flags & EntryFlag_Symlink) ? 1 : 0;
        if (snap->Name(e) == "plain") plain += (e.flags & EntryFlag_Symlink) ? 1 : 0;
    }
    CHECK(links == 1);
    CHECK(plain == 0);
    auto st = fs.Stat(t / "tree/link");
    REQUIRE(st.HasValue());
    CHECK((st->flags & EntryFlag_Symlink) != 0);
}

TEST(Win32Fs_CopyLinkJunction) {
    TempDir t;
    t.MakeDir("outside");
    t.WriteFile("outside/keep.txt", 1);
    t.MakeDir("dst");
    if (!MakeJunction(t, "link", "outside")) {
        std::printf("    (bỏ qua: không tạo được junction)\n");
        return;
    }
    Win32FileSystem fs;
    REQUIRE(fs.CopyLink(t / "link", t / "dst/link").HasValue());
    CHECK(t.Exists("dst/link/keep.txt"));   // nhìn qua liên kết mới thấy cùng nội dung
    auto st = fs.Stat(t / "dst/link");
    REQUIRE(st.HasValue());
    CHECK((st->flags & EntryFlag_Symlink) != 0);   // là liên kết, không phải bản copy

    auto again = fs.CopyLink(t / "link", t / "dst/link");
    CHECK(!again && again.Error().code == FsErrorCode::AlreadyExists);

    REQUIRE(fs.Delete(t / "dst/link", CancellationToken{}).HasValue());
    CHECK(t.Exists("outside/keep.txt"));
}

TEST(Win32Fs_GetVolume) {
    TempDir t;
    Win32FileSystem fs;
    auto v = fs.GetVolume(t.path());
    REQUIRE(v.HasValue());
    CHECK(!v->physicalId.empty());
    CHECK(!v->volumeId.empty());
    CHECK(v->totalBytes > 0);
    CHECK(v->freeBytes <= v->totalBytes);

    // Hai thư mục trên cùng ổ → cùng lane.
    auto v2 = fs.GetVolume(t / "nonexistent/child");
    REQUIRE(v2.HasValue());
    CHECK(v2->physicalId == v->physicalId);
    std::printf("    temp: %s, %s, kind=%d\n", v->physicalId.c_str(), v->volumeId.c_str(),
                static_cast<int>(v->kind));
}

// TrashMany dùng Thùng rác THẬT, nên chỉ chạy khi đặt biến môi trường DNFM_TEST_RECYCLE_BIN=<số file>
// (ví dụ 2000). In thời gian để so với SHFileOperation / Explorer. Các file tên "dnfm-test-trash-*".
TEST(Win32Fs_TrashManyOptIn) {
    char* env = nullptr;
    size_t len = 0;
    if (_dupenv_s(&env, &len, "DNFM_TEST_RECYCLE_BIN") != 0 || !env) return;
    const int count = std::max(1, std::atoi(env));
    free(env);

    TempDir t;
    std::vector<Path> paths;
    for (int i = 0; i < count; ++i) {
        const Utf8 name = "dnfm-test-trash-" + std::to_string(i) + ".txt";
        t.WriteFile(name, 1);
        paths.push_back(t / name);
    }
    struct Sink final : ITrashSink {
        int ok = 0, failed = 0;
        bool OnItemDone(size_t, const Result<void>& r) override {
            r ? ++ok : ++failed;
            return true;
        }
    } sink;
    Win32FileSystem fs;
    const ULONGLONG start = GetTickCount64();
    REQUIRE(fs.TrashMany(paths, sink, CancellationToken{}).HasValue());
    const ULONGLONG ms = GetTickCount64() - start;
    std::fprintf(stderr, "TrashMany %d files: %llu ms (%.1f ms/file)\n", count, ms, static_cast<double>(ms) / count);
    CHECK(sink.ok == count);
    CHECK(sink.failed == 0);
    for (const Path& p : paths) CHECK(GetFileAttributesW(win32::ToNativePath(p).c_str()) == INVALID_FILE_ATTRIBUTES);
}

// Huỷ giữa lô (sink trả false): TrashMany dừng, trả Cancelled, các file còn lại vẫn ở chỗ cũ.
TEST(Win32Fs_TrashManyCancelOptIn) {
    char* env = nullptr;
    size_t len = 0;
    if (_dupenv_s(&env, &len, "DNFM_TEST_RECYCLE_BIN") != 0 || !env) return;
    free(env);

    TempDir t;
    std::vector<Path> paths;
    for (int i = 0; i < 200; ++i) {
        const Utf8 name = "dnfm-test-trash-cancel-" + std::to_string(i) + ".txt";
        t.WriteFile(name, 1);
        paths.push_back(t / name);
    }
    struct Sink final : ITrashSink {
        int reported = 0;
        bool OnItemDone(size_t, const Result<void>&) override { return ++reported < 20; }
    } sink;
    Win32FileSystem fs;
    auto r = fs.TrashMany(paths, sink, CancellationToken{});
    REQUIRE(!r.HasValue());
    CHECK(r.Error().code == FsErrorCode::Cancelled);
    int remaining = 0;
    for (const Path& p : paths) remaining += GetFileAttributesW(win32::ToNativePath(p).c_str()) != INVALID_FILE_ATTRIBUTES;
    std::fprintf(stderr, "TrashMany cancel: reported %d, %d of 200 left\n", sink.reported, remaining);
    CHECK(sink.reported == 20);
    CHECK(remaining >= 170);
}

// Hoàn tác xoá: TrashMany báo chỗ của từng mục trong Thùng rác ($Recycle.Bin\<SID>\$R…), RestoreFromTrash đưa về
// chỗ cũ và dọn luôn $I. Dùng Thùng rác thật (DNFM_TEST_RECYCLE_BIN); khôi phục xong thì không để lại gì.
TEST(Win32Fs_TrashThenRestoreOptIn) {
    char* env = nullptr;
    size_t len = 0;
    if (_dupenv_s(&env, &len, "DNFM_TEST_RECYCLE_BIN") != 0 || !env) return;
    free(env);

    TempDir t;
    t.WriteFile("dnfm-test-restore.txt", 7);
    t.MakeDir("dnfm-test-restore-dir");
    t.WriteFile("dnfm-test-restore-dir/inner.txt", 3);
    const std::vector<Path> paths = {t / "dnfm-test-restore.txt", t / "dnfm-test-restore-dir"};
    struct Sink final : ITrashSink {
        std::vector<Path> where = std::vector<Path>(2);
        int ok = 0;
        void OnItemTrashedAs(size_t i, const Path& p) override { where[i] = p; }
        bool OnItemDone(size_t, const Result<void>& r) override {
            ok += r ? 1 : 0;
            return true;
        }
    } sink;
    Win32FileSystem fs;
    REQUIRE(fs.TrashMany(paths, sink, CancellationToken{}).HasValue());
    REQUIRE(sink.ok == 2);
    for (size_t i = 0; i < 2; ++i) {
        REQUIRE(!sink.where[i].Empty());
        CHECK(sink.where[i].FileName().substr(0, 2) == "$R");
        CHECK(GetFileAttributesW(win32::ToNativePath(sink.where[i]).c_str()) != INVALID_FILE_ATTRIBUTES);
        CHECK(GetFileAttributesW(win32::ToNativePath(paths[i]).c_str()) == INVALID_FILE_ATTRIBUTES);
    }
    CHECK(sink.where[0].FileName().size() > 4 && sink.where[0].FileName().substr(sink.where[0].FileName().size() - 4) == ".txt");

    // Chỗ cũ đã có file cùng tên: AlreadyExists, mục vẫn nằm trong Thùng rác.
    t.WriteFile("dnfm-test-restore.txt", 1);
    auto clash = fs.RestoreFromTrash(sink.where[0], paths[0], false);
    REQUIRE(!clash.HasValue());
    CHECK(clash.Error().code == FsErrorCode::AlreadyExists);
    CHECK(fs.RestoreFromTrash(sink.where[0], paths[0], true).HasValue());   // Replace
    REQUIRE(fs.RestoreFromTrash(sink.where[1], paths[1], false).HasValue());

    auto st = fs.Stat(paths[0]);
    REQUIRE(st.HasValue());
    CHECK(st->size == 7u);
    auto inner = fs.Stat(t / "dnfm-test-restore-dir/inner.txt");
    REQUIRE(inner.HasValue());
    CHECK(inner->size == 3u);
    for (const Path& w : sink.where) {
        CHECK(GetFileAttributesW(win32::ToNativePath(w).c_str()) == INVALID_FILE_ATTRIBUTES);
        Utf8 info = "$I" + Utf8(w.FileName().substr(2));
        CHECK(GetFileAttributesW(win32::ToNativePath(w.Parent()->Join(info)).c_str()) == INVALID_FILE_ATTRIBUTES);
    }
    // Đã khôi phục rồi: không còn trong Thùng rác.
    DeleteFileW(win32::ToNativePath(paths[0]).c_str());
    auto again = fs.RestoreFromTrash(sink.where[0], paths[0], false);
    REQUIRE(!again.HasValue());
    CHECK(again.Error().code == FsErrorCode::NotFound);
}

// Chỉ nhận mục thật sự nằm trong $Recycle.Bin: đường dẫn khác bị từ chối, không đụng tới file.
TEST(Win32Fs_RestoreFromTrashRejectsOtherPaths) {
    TempDir t;
    t.WriteFile("$Rabc.txt", 2);
    t.WriteFile("$Iabc.txt", 2);
    Win32FileSystem fs;
    auto r = fs.RestoreFromTrash(t / "$Rabc.txt", t / "restored.txt", false);
    REQUIRE(!r.HasValue());
    CHECK(r.Error().code == FsErrorCode::InvalidName);
    CHECK(GetFileAttributesW(win32::ToNativePath(t / "$Rabc.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(win32::ToNativePath(t / "$Iabc.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(win32::ToNativePath(t / "restored.txt").c_str()) == INVALID_FILE_ATTRIBUTES);
}

// Tìm kiếm trên ổ thật: tên (có dấu), độ sâu, nội dung (ReadContent theo khối 256 KB, chỗ khớp vắt qua khối).
#include "FileSearch.h"

TEST(Win32Fs_FileSearch) {
    TempDir t;
    t.MakeDir("a");
    t.MakeDir("a/b");
    t.WriteFile("Báo cáo.txt", 3);
    t.WriteFile("a/b/báo cáo cũ.md", 3);
    {
        // Nội dung: "needle" bắt đầu 3 byte trước mốc 256 KB (khối đọc đầu tiên).
        std::ofstream out(win32::ToNativePath(t / "a/big.log"), std::ios::binary);
        std::string data(256 * 1024 - 3, 'x');
        data += "needle\nTail";
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
    }
    Win32FileSystem fs;
    auto run = [&](SearchOptions o) {
        o.roots = {t.path()};
        std::vector<SearchHit> all;
        RunFileSearch(fs, o, CancellationToken{}, [&](std::vector<SearchHit>&& hits, const SearchProgress&) {
            for (auto& h : hits) all.push_back(std::move(h));
        });
        return all;
    };
    SearchOptions byName;
    byName.namePattern = "BÁO CÁO";
    CHECK(run(byName).size() == 2);
    byName.maxDepth = 1;
    CHECK(run(byName).size() == 1);

    SearchOptions byContent;
    byContent.contentText = "NEEDLE";
    const auto hits = run(byContent);
    CHECK(hits.size() == 1);
    CHECK(!hits.empty() && hits[0].path.FileName() == "big.log" && hits[0].line == 1);
}

// ----- Đích chậm (mạng / cloud): copy qua file tạm, nhật ký, dọn file sót -----

TEST(Win32Fs_StagedCopyLeavesNoTempFile) {
    TempDir t;
    t.WriteFile("src.bin", 70000);
    t.MakeDir("out");
    t.WriteFile("out/exists.bin", 3);
    Win32FileSystem fs;
    fs.SetStageAllCopies(true);
    fs.SetStagingJournalDir(t / "journal");
    RecordingSink sink;
    auto r = fs.Copy(t / "src.bin", t / "out/copy.bin", CopyOptions{}, sink, CancellationToken{});
    REQUIRE(r.HasValue());
    CHECK(t.Exists("out/copy.bin"));
    CHECK(!t.Exists("out/copy.bin.eptmp"));
    auto st = fs.Stat(t / "out/copy.bin");
    REQUIRE(st.HasValue());
    CHECK(st->size == 70000);

    // Không ghi đè: đích có sẵn → AlreadyExists, không có file tạm.
    auto exists = fs.Copy(t / "src.bin", t / "out/exists.bin", CopyOptions{}, sink, CancellationToken{});
    REQUIRE(!exists);
    CHECK(exists.Error().code == FsErrorCode::AlreadyExists);
    CHECK(fs.Stat(t / "out/exists.bin")->size == 3);
    CHECK(!t.Exists("out/exists.bin.eptmp"));

    // Ghi đè: thay nội dung qua file tạm.
    CopyOptions overwrite;
    overwrite.overwrite = true;
    REQUIRE(fs.Copy(t / "src.bin", t / "out/exists.bin", overwrite, sink, CancellationToken{}).HasValue());
    CHECK(fs.Stat(t / "out/exists.bin")->size == 70000);
    CHECK(!t.Exists("out/exists.bin.eptmp"));

    // Huỷ ngay ở lần báo tiến độ đầu: không còn file đích lẫn file tạm.
    CancellationSource cancel;
    RecordingSink cancelling(&cancel);
    auto cancelled = fs.Copy(t / "src.bin", t / "out/cancelled.bin", CopyOptions{}, cancelling, cancel.Token());
    REQUIRE(!cancelled);
    CHECK(cancelled.Error().code == FsErrorCode::Cancelled);
    CHECK(!t.Exists("out/cancelled.bin"));
    CHECK(!t.Exists("out/cancelled.bin.eptmp"));

    // Nhật ký của chính tiến trình này: mọi file tạm đều đã đóng ('+' có '-' tương ứng) → không có gì để dọn.
    CHECK(fs.CleanupStaging() == 0);
}

TEST(Win32Fs_CleanupStagingOnlyRemovesTempFilesOfDeadProcesses) {
    TempDir t;
    t.MakeDir("journal");
    t.MakeDir("share");
    t.WriteFile("share/video.mp4.eptmp", 10);     // copy dở của tiến trình đã chết
    t.WriteFile("share/done.txt.eptmp", 10);      // đã đóng trong nhật ký ('-'): không đụng tới
    t.WriteFile("share/real.txt", 10);            // không phải file tạm: không bao giờ xoá
    t.WriteFile("share/alive.bin.eptmp", 10);     // của tiến trình đang chạy (chính test này)
    auto native = [&](const char* rel) { return win32::Narrow(win32::ToNativePath(t / rel)); };
    const std::string dead = "+" + native("share/video.mp4.eptmp") + "\n" + "+" + native("share/done.txt.eptmp") + "\n" +
                             "-" + native("share/done.txt.eptmp") + "\n" + "+" + native("share/real.txt") + "\n" + "+" +
                             native("share/gone.bin.eptmp") + "\n";
    REQUIRE(win32::WriteFileAtomic(t / "journal/4294967290.txt", dead));   // pid không tồn tại
    const std::string mine = "+" + native("share/alive.bin.eptmp") + "\n";
    REQUIRE(win32::WriteFileAtomic(t / ("journal/" + std::to_string(GetCurrentProcessId()) + ".txt"), mine));

    Win32FileSystem fs;
    fs.SetStagingJournalDir(t / "journal");
    CHECK(fs.CleanupStaging() == 1);
    CHECK(!t.Exists("share/video.mp4.eptmp"));
    CHECK(t.Exists("share/done.txt.eptmp"));
    CHECK(t.Exists("share/real.txt"));
    CHECK(t.Exists("share/alive.bin.eptmp"));
    CHECK(!t.Exists("journal/4294967290.txt"));   // đã dọn hết → bỏ nhật ký
    CHECK(t.Exists("journal/" + std::to_string(GetCurrentProcessId()) + ".txt"));
}

TEST(Win32Fs_IoDomainSeparatesSyncRoots) {
    TempDir t;
    Win32FileSystem fs;
    const Utf8 local = fs.IoDomain(t / "a/b");
    CHECK(local.size() == 3 && local[1] == ':' && local[2] == '/');   // "C:/"
    CHECK(fs.IoDomain(Path("//server/share/dir")) == fs.PathKey(Path("//server/share/")));
    // Máy có thư mục đồng bộ (OneDrive, Phone Link...): mỗi thư mục là một vùng riêng, khác vùng của ổ chứa nó.
    for (const win32::SyncRoot& r : win32::ReadSyncRoots()) {
        const Utf8 d = fs.IoDomain(r.path.Join("x"));
        CHECK(d.rfind("cloud:", 0) == 0);
        CHECK(d == fs.IoDomain(r.path));
        CHECK(d != fs.IoDomain(Path(r.path.Str().substr(0, 3))));
    }
}