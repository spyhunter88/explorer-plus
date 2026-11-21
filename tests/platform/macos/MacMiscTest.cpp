// MacLaneLock, MacEnvironment, MacTags, MacIconProvider.
#include <chrono>
#include <thread>

#include "TestHarness.h"
#include "macos/MacEnvironment.h"
#include "macos/MacIconProvider.h"
#include "macos/MacLaneLock.h"
#include "macos/MacTags.h"
#include "macos/MacUtil.h"
#include "macos/TempDir.h"

using namespace std::chrono_literals;

TEST(MacLaneLock_ExcludesSecondHolder) {
    MacLaneLock a, b;   // hai "cửa sổ": mỗi lần giành khoá là một fd riêng
    REQUIRE(a.TryAcquire("disk3", 100ms));
    CHECK(!b.TryAcquire("disk3", 50ms));
    CHECK(b.TryAcquire("disk4", 50ms));   // ổ khác: không chặn
    b.Release("disk4");
    a.Release("disk3");
    CHECK(b.TryAcquire("disk3", 100ms));
    b.Release("disk3");
    CHECK(a.LockFile("net:/srv/share").find("/srv") == std::string::npos);   // '/' không lọt vào tên file
}

TEST(MacEnvironment_Directories) {
    MacEnvironment env;
    const Path home = env.HomeDirectory();
    CHECK(!home.Empty());
    CHECK(home.Str()[0] == '/');
    const Path data = env.UserDataDirectory();
    CHECK(!data.Empty());
    CHECK(data.Str().find("ExplorerPlus") != std::string::npos);
    const auto places = env.KnownPlaces();
    REQUIRE(!places.empty());
    CHECK(places.front().path == home);
    const auto drives = env.Drives();
    REQUIRE(!drives.empty());
    CHECK(drives.front().root == Path("/"));
    CHECK(drives.front().totalBytes > 0);
    CHECK(!drives.front().usb);
}

TEST(MacTags_RoundTrip) {
    TempDir t;
    t.WriteFile("tagged.txt", 1);
    const Path p = t / "tagged.txt";
    CHECK(macos::ReadTags(p).empty());
    std::vector<macos::FinderTag> tags{{"Red", 6}, {"Dự án", 0}};
    REQUIRE(macos::WriteTags(p, tags));
    const auto back = macos::ReadTags(p);
    REQUIRE(back.size() == 2);
    CHECK(back[0].name == "Red" && back[0].color == 6);
    CHECK(back[1].name == "Dự án" && back[1].color == 0);
    REQUIRE(macos::WriteTags(p, {}));
    CHECK(macos::ReadTags(p).empty());
    const auto standard = macos::StandardTags();
    CHECK(standard.size() == 7);
    CHECK(standard.front().color == 6);   // Đỏ đứng đầu như sidebar của Finder
}

TEST(MacIcon_ClassAndFileIcons) {
    MacIconProvider icons;
    auto folder = icons.GetClassIcon(macos::kIconClassFolder, Path("/tmp"), 32);
    REQUIRE(folder);
    CHECK(folder->width == 32 && folder->height == 32);
    CHECK(folder->pixels.size() == size_t(32) * 32 * 4);
    bool anyOpaque = false;
    for (size_t i = 3; i < folder->pixels.size(); i += 4) anyOpaque = anyOpaque || folder->pixels[i] > 0;
    CHECK(anyOpaque);
    auto app = icons.GetIcon(Path("/System/Applications/Calculator.app"), 64);
    CHECK(app && app->width == 64);
    CHECK(icons.GetOverlayIndex(Path("/tmp")) == 0);
    // Thumbnail của file không phải ảnh: không có, nhưng không treo.
    TempDir t;
    t.WriteFile("x.bin", 10);
    (void)icons.GetThumbnail(t / "x.bin", 64, CancellationToken{});
}
