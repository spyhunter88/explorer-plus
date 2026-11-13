#pragma once
// Huỷ tác vụ nền. Không dùng std::stop_token vì libc++ của Apple hỗ trợ chậm.
// Xem docs/ARCHITECTURE.md §4.

#include <atomic>
#include <memory>

class CancellationToken {
public:
    // Token không bao giờ bị huỷ.
    CancellationToken() = default;

    bool IsCancelled() const noexcept {
        return flag_ && flag_->load(std::memory_order_relaxed);
    }

private:
    friend class CancellationSource;
    explicit CancellationToken(std::shared_ptr<const std::atomic<bool>> flag)
        : flag_(std::move(flag)) {}

    std::shared_ptr<const std::atomic<bool>> flag_;
};

class CancellationSource {
public:
    CancellationSource() : flag_(std::make_shared<std::atomic<bool>>(false)) {}

    CancellationToken Token() const { return CancellationToken(flag_); }
    void Cancel() noexcept { flag_->store(true, std::memory_order_relaxed); }
    bool IsCancelled() const noexcept { return flag_->load(std::memory_order_relaxed); }

private:
    std::shared_ptr<std::atomic<bool>> flag_;
};
