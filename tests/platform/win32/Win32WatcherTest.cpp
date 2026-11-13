// Win32Watcher trên thư mục thật.

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

#include "win32/Win32Watcher.h"

#include "TestHarness.h"
#include "win32/TempDir.h"

using namespace std::chrono_literals;

namespace {

// Gom các ChangeBatch nhận được từ luồng watcher.
struct Collector {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<ChangeBatch> batches;

    std::function<void(ChangeBatch)> Callback() {
        return [this](ChangeBatch b) {
            {
                std::lock_guard lock(mutex);
                batches.push_back(std::move(b));
            }
            cv.notify_all();
        };
    }

    template <class Pred>
    bool WaitFor(Pred pred, std::chrono::milliseconds timeout = 3000ms) {
        std::unique_lock lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return pred(batches); });
    }

    size_t Count() {
        std::lock_guard lock(mutex);
        return batches.size();
    }
};

bool HasChange(const std::vector<ChangeBatch>& batches, ChangeKind kind, std::string_view name) {
    for (const auto& b : batches)
        for (const auto& c : b.changes)
            if (c.kind == kind && c.name == name) return true;
    return false;
}

} // namespace

TEST(Win32Watcher_ReportsAddRenameRemove) {
    TempDir t;
    Collector got;
    Win32Watcher watcher;
    const WatchId id = watcher.Watch(t.path(), got.Callback());

    t.WriteFile("mới.txt", 1);
    REQUIRE(got.WaitFor([](auto& b) { return HasChange(b, ChangeKind::Added, "mới.txt"); }));

    MoveFileW(win32::ToNativePath(t / "mới.txt").c_str(), win32::ToNativePath(t / "renamed.txt").c_str());
    REQUIRE(got.WaitFor([](auto& b) {
        for (const auto& batch : b)
            for (const auto& c : batch.changes)
                if (c.kind == ChangeKind::Renamed && c.name == "renamed.txt" && c.oldName == "mới.txt") return true;
        return false;
    }));

    DeleteFileW(win32::ToNativePath(t / "renamed.txt").c_str());
    REQUIRE(got.WaitFor([](auto& b) { return HasChange(b, ChangeKind::Removed, "renamed.txt"); }));

    {
        std::lock_guard lock(got.mutex);
        for (const auto& b : got.batches) CHECK(b.dir == t.path());
    }
    watcher.Unwatch(id);
}

TEST(Win32Watcher_UnwatchStopsCallbacks) {
    TempDir t;
    Collector got;
    Win32Watcher watcher;
    const WatchId id = watcher.Watch(t.path(), got.Callback());
    t.WriteFile("one.txt", 1);
    REQUIRE(got.WaitFor([](auto& b) { return !b.empty(); }));

    watcher.Unwatch(id);
    const size_t before = got.Count();
    t.WriteFile("two.txt", 1);
    std::this_thread::sleep_for(300ms);
    CHECK(got.Count() == before);
}

TEST(Win32Watcher_MissingDirectoryReportsOverflow) {
    TempDir t;
    Collector got;
    Win32Watcher watcher;
    const WatchId id = watcher.Watch(t / "missing", got.Callback());
    REQUIRE(got.WaitFor([](auto& b) { return !b.empty(); }));
    {
        std::lock_guard lock(got.mutex);
        CHECK(got.batches[0].overflow);
        CHECK(got.batches[0].dir == t / "missing");
    }
    watcher.Unwatch(id);
}

TEST(Win32Watcher_DeletedDirectoryIsReported) {
    TempDir t;
    t.MakeDir("watched");
    t.WriteFile("watched/x.txt", 1);
    Collector got;
    Win32Watcher watcher;
    const WatchId id = watcher.Watch(t / "watched", got.Callback());

    Win32FileSystem fs;
    REQUIRE(fs.Delete(t / "watched", CancellationToken{}).HasValue());   // FILE_SHARE_DELETE: không bị chặn
    REQUIRE(got.WaitFor([](auto& b) { return !b.empty(); }));

    // Core sẽ liệt kê lại và thấy lỗi.
    auto listing = fs.Enumerate(t / "watched", CancellationToken{});
    CHECK(!listing);
    watcher.Unwatch(id);
    CHECK(!t.Exists("watched"));
}

TEST(Win32Watcher_ManyWatchesAndDestroy) {
    TempDir t;
    Collector got;
    {
        Win32Watcher watcher;
        for (int i = 0; i < 20; ++i) {
            const Utf8 name = "d" + std::to_string(i);
            t.MakeDir(name);
            watcher.Watch(t / name, got.Callback());
        }
        t.WriteFile("d7/x.txt", 1);
        REQUIRE(got.WaitFor([&](auto& b) {
            for (const auto& batch : b)
                if (batch.dir == t / "d7") return true;
            return false;
        }));
        // Huỷ watcher khi còn 20 lần đọc đang chờ.
    }
    const size_t after = got.Count();
    t.WriteFile("d3/y.txt", 1);
    std::this_thread::sleep_for(100ms);
    CHECK(got.Count() == after);
}
