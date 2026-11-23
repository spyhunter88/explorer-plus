// Icon, Environment, và kiểm thử đầu-cuối: Core (VirtualFS, TabManager, JobQueue) + platform Win32.

#include <chrono>
#include <memory>

#include "JobQueue.h"
#include "TabManager.h"
#include "VirtualFS.h"
#include "win32/Win32Environment.h"
#include "win32/Win32FileSystem.h"
#include "win32/Win32IconProvider.h"
#include "win32/Win32LaneLock.h"
#include "win32/Win32Watcher.h"

#include <string>
#include <thread>

#include "TestHarness.h"
#include "fakes/QueueAppHost.h"
#include "win32/TempDir.h"

using namespace std::chrono_literals;

namespace {

bool HasVisiblePixel(const Bitmap& b) {
    for (size_t i = 3; i < b.pixels.size(); i += 4)
        if (b.pixels[i] != 0) return true;
    return false;
}

bool IsPremultiplied(const Bitmap& b) {
    for (size_t i = 0; i + 3 < b.pixels.size(); i += 4)
        if (b.pixels[i] > b.pixels[i + 3] || b.pixels[i + 1] > b.pixels[i + 3] || b.pixels[i + 2] > b.pixels[i + 3])
            return false;
    return true;
}

} // namespace

TEST(Win32Icon_ClassAndFileIcons) {
    win32::ComScope com;   // luồng icon phải là STA
    TempDir t;
    t.WriteFile("sample.txt", 1);
    Win32FileSystem fs;
    auto listing = fs.Enumerate(t.path(), CancellationToken{});
    REQUIRE(listing.HasValue());
    const uint32_t txtClass = listing.Value().entries[0].iconClass;

    Win32IconProvider icons;
    for (uint32_t size : {16u, 32u, 48u}) {
        auto icon = icons.GetClassIcon(txtClass, t / "sample.txt", size);
        REQUIRE(icon.HasValue());
        CHECK(icon->width == size);
        CHECK(icon->height == size);
        CHECK(icon->stride == size * 4);
        CHECK(icon->pixels.size() == static_cast<size_t>(size) * size * 4);
        CHECK(HasVisiblePixel(*icon));
        CHECK(IsPremultiplied(*icon));
    }

    auto folder = icons.GetClassIcon(win32::kIconClassFolder, t.path(), 32);
    REQUIRE(folder.HasValue());
    CHECK(HasVisiblePixel(*folder));

    auto own = icons.GetIcon(t / "sample.txt", 32);
    REQUIRE(own.HasValue());
    CHECK(own->width == 32);

    // Icon lớn của loại file không có icon 256px: không được là một chấm nhỏ trong khung lớn.
    t.WriteFile("lạ.khongcoloainay", 1);
    auto big = icons.GetIcon(t / "lạ.khongcoloainay", 96);
    REQUIRE(big.HasValue());
    uint32_t maxX = 0, maxY = 0;
    for (uint32_t y = 0; y < big->height; ++y)
        for (uint32_t x = 0; x < big->width; ++x)
            if (big->pixels[static_cast<size_t>(y) * big->stride + x * 4 + 3] != 0) {
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
    CHECK(maxX + 1 >= big->width / 2);   // nội dung trải ít nhất nửa khung
    CHECK(maxY + 1 >= big->height / 2);
}

TEST(Win32Icon_OverlayForShortcut) {
    win32::ComScope com;
    TempDir t;
    t.WriteFile("plain.txt", 1);
    Win32IconProvider icons;
    CHECK(icons.GetOverlayIndex(t / "plain.txt") == 0);   // file thường: không overlay

    // Shortcut (.lnk) luôn có overlay mũi tên của Windows.
    const std::wstring lnk = win32::ToShellPath(t / "link.lnk");
    const std::wstring target = win32::ToShellPath(t / "plain.txt");
    const std::wstring ps = L"powershell -NoProfile -Command \"$s=(New-Object -ComObject WScript.Shell).CreateShortcut('" +
                            lnk + L"');$s.TargetPath='" + target + L"';$s.Save()\" >nul 2>&1";
    if (_wsystem(ps.c_str()) != 0 || !t.Exists("link.lnk")) {
        std::printf("    (bỏ qua: không tạo được shortcut)\n");
        return;
    }
    const int overlay = icons.GetOverlayIndex(t / "link.lnk");
    CHECK(overlay > 0);
    auto image = icons.GetOverlayImage(overlay, 16);
    REQUIRE(image.HasValue());
    CHECK(image->width == 16);
    CHECK(HasVisiblePixel(*image));

    CHECK(!icons.GetOverlayImage(0, 16));
}

TEST(Win32Icon_ThumbnailDoesNotCrash) {
    win32::ComScope com;
    TempDir t;
    t.WriteFile("doc.txt", 10);
    Win32IconProvider icons;
    auto thumb = icons.GetThumbnail(t / "doc.txt", 96, CancellationToken{});
    // Tuỳ máy có thumbnail handler hay không; chỉ cần trả kết quả hợp lệ.
    if (thumb) CHECK(thumb->width > 0 && thumb->pixels.size() == static_cast<size_t>(thumb->stride) * thumb->height);
    else CHECK(thumb.Error().code != FsErrorCode::Unknown || thumb.Error().nativeCode != 0);

    CancellationSource cancelled;
    cancelled.Cancel();
    auto none = icons.GetThumbnail(t / "doc.txt", 96, cancelled.Token());
    CHECK(!none && none.Error().code == FsErrorCode::Cancelled);
}

TEST(Win32Environment_Directories) {
    Win32Environment env;
    const Path data = env.UserDataDirectory();
    CHECK(data.FileName() == "ExplorerPlus");
    CHECK(PathRootLength(data.Str()) == 3);   // "X:/"

    Win32FileSystem fs;
    auto home = fs.Stat(env.HomeDirectory());
    REQUIRE(home.HasValue());
    CHECK((home->flags & EntryFlag_Directory) != 0);
}

TEST(Win32Environment_DataDirConfig) {
    const std::wstring exe = L"D:\\Portables\\ExplorerPlus";
    auto resolve = [&](std::string_view s) { return Win32Environment::ResolveDataDirConfig(exe, s).Str(); };
    CHECK(resolve("") == "D:/Portables/ExplorerPlus");
    CHECK(resolve("\xEF\xBB\xBF\r\n  \r\n") == "D:/Portables/ExplorerPlus");
    CHECK(resolve("# comment\r\ndata\r\n") == "D:/Portables/ExplorerPlus/data");
    CHECK(resolve("..\\Shared\\") == "D:/Portables/Shared");
    CHECK(resolve("  \"E:\\My Data\"  ") == "E:/My Data");
    CHECK(resolve("E:/x/y/") == "E:/x/y");
}
TEST(Win32Environment_KnownPlacesAndDrives) {
    Win32Environment env;
    const auto places = env.KnownPlaces();
    REQUIRE(!places.empty());
    CHECK(places[0].path == env.HomeDirectory());
    for (const auto& p : places) {
        CHECK(!p.name.empty());
        CHECK(PathRootLength(p.path.Str()) == 3);
    }

    // Ổ chứa Windows phải có trong danh sách, sẵn sàng, có dung lượng.
    wchar_t windir[MAX_PATH] = {};
    GetWindowsDirectoryW(windir, MAX_PATH);
    const Path systemRoot = win32::FromNativePath(std::wstring(windir, 3));
    bool found = false;
    for (const auto& d : env.Drives()) {
        CHECK(!d.displayName.empty());
        if (d.root == systemRoot) {
            found = true;
            CHECK(d.ready);
            CHECK(d.totalBytes > 0);
            CHECK(d.freeBytes <= d.totalBytes);
            CHECK(!d.usb);   // ổ hệ thống không bao giờ có Eject / Format, kể cả Windows To Go
        }
    }
    CHECK(found);
}

TEST(Win32Environment_RecentItems) {
    Win32Environment env;
    const auto recent = env.RecentItems(15);
    CHECK(recent.size() <= 15);
    Win32FileSystem fs;
    for (const auto& r : recent) {
        CHECK(!r.name.empty());
        auto st = fs.Stat(r.path);   // chỉ trả về mục còn tồn tại
        CHECK(st.HasValue());
        if (st) CHECK(((st->flags & EntryFlag_Directory) != 0) == r.directory);
    }
    CHECK(env.RecentItems(0).empty());
    std::printf("    %zu mục gần đây\n", recent.size());
}

TEST(Win32EndToEnd_CopyShowsUpInOpenTab) {
    TempDir t;
    t.MakeDir("src");
    t.MakeDir("src/sub");
    t.WriteFile("src/a.txt", 1000);
    t.WriteFile("src/sub/b.txt", 2000);
    t.MakeDir("dst");

    QueueAppHost host;
    Win32FileSystem fs;
    Win32Watcher watcher;
    VirtualFSOptions vfsOptions;
    vfsOptions.debounce = 20ms;
    auto vfs = std::make_unique<VirtualFS>(fs, watcher, host, vfsOptions);
    auto tabs = std::make_unique<TabManager>(*vfs, host);
    auto jobs = std::make_unique<JobQueue>(fs, host);

    const TabId tab = tabs->NewTab(PaneSide::Right, t / "dst");
    REQUIRE(host.PumpUntil([&] { return tabs->FindTab(tab)->loadState == LoadState::Idle; }));
    CHECK(tabs->FindTab(tab)->view.RowCount() == 0);

    JobRequest request;
    request.type = JobType::Copy;
    request.sources = {t / "src"};
    request.targetDir = t / "dst";
    const JobId job = jobs->Submit(request);

    REQUIRE(host.PumpUntil([&] { return !jobs->HasActiveJobs(); }, 10000ms));
    const auto progress = jobs->Snapshot();
    REQUIRE(progress.size() == 1);
    CHECK(progress[0].id == job);
    CHECK(progress[0].state == JobState::Completed);
    CHECK(progress[0].bytesDone == 3000);
    CHECK(t.Exists("dst/src/sub/b.txt"));

    // Watcher thật → VirtualFS → TabManager: tab đích tự cập nhật.
    REQUIRE(host.PumpUntil([&] {
        const DirectoryView& v = tabs->FindTab(tab)->view;
        return v.RowCount() == 1 && v.RowName(0) == "src";
    }));

    // Xoá thư mục đang mở → tab báo "mất", thư mục cha còn.
    tabs->Navigate(tab, t / "dst/src");
    REQUIRE(host.PumpUntil([&] { return tabs->FindTab(tab)->currentPath == t / "dst/src"; }));
    REQUIRE(fs.Delete(t / "dst/src", CancellationToken{}).HasValue());
    REQUIRE(host.PumpUntil([&] {
        const auto& lost = tabs->FindTab(tab)->lost;
        return lost && lost->parentStatus == ParentStatus::Available;
    }));
    CHECK(tabs->ResolveLostDirectory(tab, LostDirectoryAction::GoToParent));
    REQUIRE(host.PumpUntil([&] { return tabs->FindTab(tab)->currentPath == t / "dst"; }));

    jobs.reset();
    tabs.reset();
    vfs.reset();
}

TEST(Win32LaneLock_ExcludesSecondHolder) {
    using namespace std::chrono_literals;
    Win32LaneLock first, second;   // hai đối tượng = hai handle riêng, như hai tiến trình
    const Utf8 key = R"(\\.\PhysicalDrive-test-)" + std::to_string(GetCurrentProcessId());
    REQUIRE(first.TryAcquire(key, 0ms));
    bool got = true;
    std::thread other([&] { got = second.TryAcquire(key, 100ms); });
    other.join();
    CHECK(!got);
    first.Release(key);
    std::thread later([&] {
        got = second.TryAcquire(key, 1000ms);
        if (got) second.Release(key);
    });
    later.join();
    CHECK(got);
    CHECK(Win32LaneLock::MutexName(key).find(L'\\', 6) == std::wstring::npos);   // chỉ một dấu '\' (sau "Local")
}
