#pragma once
// IAppHost giả: PostToUI xếp hàng, luồng test đóng vai UI thread và "bơm" hàng đợi.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>

#include "ports/IAppHost.h"

class QueueAppHost : public IAppHost {
public:
    void PostToUI(std::function<void()> task) override {
        {
            std::lock_guard lock(mutex_);
            queue_.push_back(std::move(task));
        }
        cv_.notify_all();
    }

    void RequestRender() override { ++renderRequests; }

    // Chạy mọi task đang chờ (trên luồng gọi). Trả về số task đã chạy.
    size_t PumpOnce() {
        std::deque<std::function<void()>> local;
        {
            std::lock_guard lock(mutex_);
            local.swap(queue_);
        }
        for (auto& task : local) task();
        return local.size();
    }

    // Bơm cho tới khi pred() đúng hoặc hết thời gian.
    template <class Pred>
    bool PumpUntil(Pred pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            PumpOnce();
            if (pred()) return true;
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::unique_lock lock(mutex_);
            cv_.wait_for(lock, std::chrono::milliseconds(5), [this] { return !queue_.empty(); });
        }
    }

    // Bơm liên tục trong một khoảng thời gian (để kết quả đến muộn kịp tới).
    void PumpFor(std::chrono::milliseconds duration) {
        PumpUntil([] { return false; }, duration);
    }

    std::atomic<int> renderRequests{0};

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
};
