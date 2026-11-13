#pragma once
// Một luồng nền (COM STA) cho các việc lẻ có thể chặn: đổi tên, tạo thư mục, mở file bằng Shell...
// Kết quả đưa về UI thread bằng IAppHost::PostToUI.

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#include "win32/Win32Util.h"

class BackgroundRunner {
public:
    BackgroundRunner() {
        thread_ = std::thread([this] {
            win32::ComScope com;
            for (;;) {
                std::function<void()> task;
                {
                    std::unique_lock lock(mutex_);
                    cv_.wait(lock, [this] { return stop_ || !tasks_.empty(); });
                    if (stop_) return;
                    task = std::move(tasks_.front());
                    tasks_.pop_front();
                }
                task();
            }
        });
    }

    ~BackgroundRunner() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            tasks_.clear();
        }
        cv_.notify_all();
        thread_.join();
    }

    BackgroundRunner(const BackgroundRunner&) = delete;
    BackgroundRunner& operator=(const BackgroundRunner&) = delete;

    void Post(std::function<void()> task) {
        {
            std::lock_guard lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        cv_.notify_one();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> tasks_;
    bool stop_ = false;
    std::thread thread_;
};
