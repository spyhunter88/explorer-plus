#pragma once
// IAppHost cho macOS: PostToUI = dispatch_async lên main queue (FIFO); RequestRender gộp nhiều lần gọi
// thành một lần vẽ lại ở vòng lặp sự kiện kế tiếp. Xem docs/ARCHITECTURE.md §4.
//
// Mỗi cửa sổ có một MacAppHost. Detach() (main thread, khi cửa sổ đóng) bỏ mọi task chưa chạy — giống
// Win32AppHost::Detach — để không task nào chạm vào cửa sổ đã đóng.
#include <atomic>
#include <functional>
#include <memory>

#include "ports/IAppHost.h"

class MacAppHost final : public IAppHost {
public:
    explicit MacAppHost(std::function<void()> render);
    ~MacAppHost() override;

    void Detach();

    void PostToUI(std::function<void()> task) override;
    void RequestRender() override;

private:
    struct State {
        std::atomic<bool>     attached{true};
        std::atomic<bool>     renderPending{false};
        std::function<void()> render;   // chỉ đọc / ghi trên main thread
    };
    std::shared_ptr<State> state_;
};
