#pragma once
// IAppHost cho Windows: đưa việc về UI thread qua PostMessage, gộp yêu cầu vẽ lại.
// Xem docs/ARCHITECTURE.md §4.

#include <windows.h>

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>

#include "ports/IAppHost.h"

class Win32AppHost final : public IAppHost {
public:
    static constexpr UINT kDispatchMessage = WM_APP + 1;
    static constexpr UINT kRenderMessage = WM_APP + 2;

    // Gắn với cửa sổ chính (UI thread). Các task gửi trước đó sẽ được chạy.
    void Attach(HWND hwnd);
    // Gỡ khỏi cửa sổ (UI thread, trước khi cửa sổ bị huỷ). Bỏ mọi task đang chờ.
    void Detach();

    void PostToUI(std::function<void()> task) override;
    void RequestRender() override;

    // Gọi từ window proc khi nhận kDispatchMessage.
    void Dispatch();
    // Gọi từ window proc khi nhận kRenderMessage.
    void OnRenderMessage();

private:
    std::mutex                        mutex_;
    std::deque<std::function<void()>> queue_;
    HWND                              hwnd_ = nullptr;
    DWORD                             uiThread_ = 0;
    bool                              dispatchPosted_ = false;
    std::atomic<bool>                 renderPosted_{false};
};
