#pragma once
// Các việc lẻ có thể chặn (đổi tên, tạo thư mục, mở file bằng Shell, đọc xem trước, nạp cây thư mục...) trên luồng
// nền COM STA. Kết quả đưa về UI thread bằng IAppHost::PostToUI.
//
// Việc xếp hàng theo VÙNG I/O (IFileSystem::IoDomain của đường dẫn nó chạm tới; "" = việc cục bộ / không gắn
// đường dẫn). Trong một vùng, việc chạy lần lượt đúng thứ tự gửi; các vùng chạy song song, nên một ổ mạng chết
// hay điện thoại chậm chỉ làm chậm việc của chính nó — xem trước file trên SSD không phải chờ sau nó.
// Luồng được tạo khi có việc chạy được mà không còn luồng rảnh (kể cả khi luồng cũ đang kẹt), tối đa kMaxThreads.
//
// Huỷ: bỏ việc chưa chạy rồi join. Luồng kẹt ở ổ mạng chết làm join chờ — khi thoát app, ShutdownWatchdog
// (MainWindow.cpp) kết thúc tiến trình sau kShutdownGraceMs.
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "win32/Win32Util.h"

class BackgroundRunner {
public:
    static constexpr size_t kMaxThreads = 16;

    BackgroundRunner() = default;
    ~BackgroundRunner() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            domains_.clear();
        }
        cv_.notify_all();
        for (auto& t : threads_)
            if (t.joinable()) t.join();
    }

    BackgroundRunner(const BackgroundRunner&) = delete;
    BackgroundRunner& operator=(const BackgroundRunner&) = delete;

    // Việc không chạm đường dẫn cụ thể (hoặc chỉ chạm ổ cục bộ nhanh).
    void Post(std::function<void()> task) { Post(std::string(), std::move(task)); }

    // `domain`: IFileSystem::IoDomain của đường dẫn mà việc sẽ chạm tới.
    void Post(const std::string& domain, std::function<void()> task) {
        {
            std::lock_guard lock(mutex_);
            if (stop_) return;
            domains_[domain].tasks.push_back(Task{nextSeq_++, std::move(task)});
            if (idle_ == 0 && threads_.size() < kMaxThreads) threads_.emplace_back([this] { Loop(); });
        }
        cv_.notify_one();
    }

    // Vùng đang có việc chạy quá `ms` mili giây (dùng để báo "đang chờ ổ mạng..."). Gọi được từ mọi luồng.
    bool Busy(const std::string& domain, unsigned long long ms) const {
        std::lock_guard lock(mutex_);
        const auto it = domains_.find(domain);
        return it != domains_.end() && it->second.running && GetTickCount64() - it->second.startedAt >= ms;
    }

private:
    struct Task {
        unsigned long long    seq;
        std::function<void()> run;
    };
    struct Domain {
        std::deque<Task>   tasks;
        bool               running = false;
        unsigned long long startedAt = 0;
    };

    // Việc đến sớm nhất trong các vùng đang rảnh. Gọi khi giữ mutex_.
    bool Take(std::string& domain, std::function<void()>& run) {
        Domain* best = nullptr;
        const std::string* bestKey = nullptr;
        for (auto& [key, d] : domains_) {
            if (d.running || d.tasks.empty()) continue;
            if (!best || d.tasks.front().seq < best->tasks.front().seq) {
                best = &d;
                bestKey = &key;
            }
        }
        if (!best) return false;
        domain = *bestKey;
        run = std::move(best->tasks.front().run);
        best->tasks.pop_front();
        best->running = true;
        best->startedAt = GetTickCount64();
        return true;
    }

    void Loop() {
        win32::ComScope com;
        std::unique_lock lock(mutex_);
        for (;;) {
            if (stop_) return;
            std::string domain;
            std::function<void()> run;
            if (!Take(domain, run)) {
                ++idle_;
                cv_.wait(lock);
                --idle_;
                continue;
            }
            lock.unlock();
            run();
            run = nullptr;   // huỷ capture ngoài khoá
            lock.lock();
            if (auto it = domains_.find(domain); it != domains_.end()) {
                it->second.running = false;
                if (it->second.tasks.empty()) domains_.erase(it);
            }
            cv_.notify_all();   // vùng này vừa rảnh
        }
    }

    mutable std::mutex                       mutex_;
    std::condition_variable                  cv_;
    std::unordered_map<std::string, Domain>  domains_;
    unsigned long long                       nextSeq_ = 0;
    size_t                                   idle_ = 0;
    bool                                     stop_ = false;
    std::vector<std::thread>                 threads_;
};
