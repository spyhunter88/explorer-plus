#pragma once
// IDirectoryWatcher giả: test gọi Fire() để giả lập sự kiện từ OS.

#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "ports/IDirectoryWatcher.h"

class FakeWatcher : public IDirectoryWatcher {
public:
    WatchId Watch(const Path& dir, std::function<void(ChangeBatch)> onChange) override {
        std::lock_guard lock(mutex_);
        const WatchId id = nextId_++;
        watches_.emplace(id, std::make_pair(dir, std::move(onChange)));
        return id;
    }

    void Unwatch(WatchId id) override {
        std::lock_guard lock(mutex_);
        watches_.erase(id);
    }

    void Fire(const Path& dir, ChangeBatch batch) {
        std::vector<std::function<void(ChangeBatch)>> targets;
        {
            std::lock_guard lock(mutex_);
            for (auto& [id, w] : watches_)
                if (w.first == dir) targets.push_back(w.second);
        }
        batch.dir = dir;
        for (auto& cb : targets) cb(batch);
    }

    size_t WatchCount(const Path& dir) {
        std::lock_guard lock(mutex_);
        size_t n = 0;
        for (auto& [id, w] : watches_)
            if (w.first == dir) ++n;
        return n;
    }

    size_t TotalCount() {
        std::lock_guard lock(mutex_);
        return watches_.size();
    }

private:
    std::mutex mutex_;
    WatchId nextId_ = 1;
    std::map<WatchId, std::pair<Path, std::function<void(ChangeBatch)>>> watches_;
};
