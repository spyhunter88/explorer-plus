// MacWatcher (FSEvents) trên thư mục thật.
#include <stdio.h>   // rename
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "TestHarness.h"
#include "macos/MacWatcher.h"
#include "macos/TempDir.h"

using namespace std::chrono_literals;

namespace {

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
    bool WaitFor(Pred pred, std::chrono::milliseconds timeout = 5000ms) {
        std::unique_lock lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return pred(batches); });
    }
    size_t Count() {
        std::lock_guard lock(mutex);
        return batches.size();
    }
};

bool Has(const std::vector<ChangeBatch>& batches, ChangeKind kind, std::string_view name) {
    for (const auto& b : batches)
        for (const auto& c : b.changes)
            if (c.kind == kind && c.name == name) return true;
    return false;
}

bool Overflow(const std::vector<ChangeBatch>& batches) {
    for (const auto& b : batches)
        if (b.overflow) return true;
    return false;
}

} // namespace

TEST(MacWatcher_ReportsAddRenameRemove) {
    TempDir t;
    Collector got;
    MacWatcher watcher;
    const WatchId id = watcher.Watch(t.path(), got.Callback());
    std::this_thread::sleep_for(200ms);   // FSEvents bắt đầu nhận sự kiện sau khi stream chạy

    t.WriteFile("new.txt", 1);
    REQUIRE(got.WaitFor([](auto& b) { return Has(b, ChangeKind::Added, "new.txt"); }));
    REQUIRE(rename((t / "new.txt").Str().c_str(), (t / "renamed.txt").Str().c_str()) == 0);
    REQUIRE(got.WaitFor([](auto& b) { return Has(b, ChangeKind::Added, "renamed.txt"); }));
    REQUIRE(unlink((t / "renamed.txt").Str().c_str()) == 0);
    REQUIRE(got.WaitFor([](auto& b) { return Has(b, ChangeKind::Removed, "renamed.txt"); }));
    // Mục sâu hơn một cấp không được báo như mục con trực tiếp.
    t.MakeDir("sub");
    t.WriteFile("sub/deep.txt", 1);
    std::this_thread::sleep_for(500ms);
    {
        std::lock_guard lock(got.mutex);
        CHECK(!Has(got.batches, ChangeKind::Added, "deep.txt"));
        for (const auto& b : got.batches) CHECK(b.dir == t.path());
    }
    watcher.Unwatch(id);
}

TEST(MacWatcher_UnwatchStopsCallbacks) {
    TempDir t;
    Collector got;
    MacWatcher watcher;
    const WatchId id = watcher.Watch(t.path(), got.Callback());
    std::this_thread::sleep_for(200ms);
    watcher.Unwatch(id);
    const size_t before = got.Count();
    t.WriteFile("after.txt", 1);
    std::this_thread::sleep_for(600ms);
    CHECK(got.Count() == before);
}

TEST(MacWatcher_MissingDirectoryReportsOverflow) {
    TempDir t;
    Collector got;
    MacWatcher watcher;
    watcher.Watch(t / "does-not-exist", got.Callback());
    CHECK(got.WaitFor([](auto& b) { return Overflow(b); }, 2000ms));
}

TEST(MacWatcher_DeletedDirectoryIsReported) {
    TempDir t;
    t.MakeDir("watched");
    Collector got;
    MacWatcher watcher;
    watcher.Watch(t / "watched", got.Callback());
    std::this_thread::sleep_for(200ms);
    REQUIRE(rmdir((t / "watched").Str().c_str()) == 0);
    CHECK(got.WaitFor([](auto& b) { return Overflow(b); }));
}

TEST(MacWatcher_ManyWatchesAndDestroy) {
    TempDir t;
    Collector got;
    {
        MacWatcher watcher;
        for (int i = 0; i < 20; ++i) {
            t.MakeDir("d" + std::to_string(i));
            watcher.Watch(t / ("d" + std::to_string(i)), got.Callback());
        }
        t.WriteFile("d3/x", 1);
        std::this_thread::sleep_for(100ms);
    }   // huỷ khi stream còn chạy: không treo, không gọi callback sau đó
    const size_t after = got.Count();
    t.WriteFile("d4/y", 1);
    std::this_thread::sleep_for(300ms);
    CHECK(got.Count() == after);
}
