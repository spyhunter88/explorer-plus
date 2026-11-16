#pragma once
// ILaneLock giả: một std::timed_mutex cho mỗi key. Dùng chung một đối tượng cho hai JobQueue trong cùng
// test để giả lập hai cửa sổ (hai tiến trình) ghi vào cùng ổ.

#include <map>
#include <memory>
#include <mutex>

#include "ports/ILaneLock.h"

class FakeLaneLock final : public ILaneLock {
public:
    bool TryAcquire(const Utf8& key, std::chrono::milliseconds wait) override {
        return MutexFor(key).try_lock_for(wait);
    }
    void Release(const Utf8& key) override { MutexFor(key).unlock(); }

private:
    std::timed_mutex& MutexFor(const Utf8& key) {
        std::lock_guard lock(mutex_);
        auto& m = locks_[key];
        if (!m) m = std::make_unique<std::timed_mutex>();
        return *m;
    }

    std::mutex mutex_;
    std::map<Utf8, std::unique_ptr<std::timed_mutex>> locks_;
};
