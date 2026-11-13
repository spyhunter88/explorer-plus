#include "Win32AppHost.h"

void Win32AppHost::Attach(HWND hwnd) {
    bool post = false;
    {
        std::lock_guard lock(mutex_);
        hwnd_ = hwnd;
        uiThread_ = GetCurrentThreadId();
        post = !queue_.empty() && !dispatchPosted_;
        if (post) dispatchPosted_ = true;
    }
    if (post) PostMessageW(hwnd, kDispatchMessage, 0, 0);
}

void Win32AppHost::Detach() {
    std::lock_guard lock(mutex_);
    hwnd_ = nullptr;
    queue_.clear();
}

void Win32AppHost::PostToUI(std::function<void()> task) {
    HWND target = nullptr;
    {
        std::lock_guard lock(mutex_);
        queue_.push_back(std::move(task));
        if (hwnd_ && !dispatchPosted_) {
            dispatchPosted_ = true;
            target = hwnd_;
        }
    }
    if (target) PostMessageW(target, kDispatchMessage, 0, 0);
}

void Win32AppHost::RequestRender() {
    HWND hwnd;
    DWORD ui;
    {
        std::lock_guard lock(mutex_);
        hwnd = hwnd_;
        ui = uiThread_;
    }
    if (!hwnd) return;
    if (GetCurrentThreadId() == ui) {
        InvalidateRect(hwnd, nullptr, FALSE);   // WM_PAINT tự gộp
        return;
    }
    if (!renderPosted_.exchange(true)) PostMessageW(hwnd, kRenderMessage, 0, 0);
}

void Win32AppHost::OnRenderMessage() {
    renderPosted_ = false;
    HWND hwnd;
    {
        std::lock_guard lock(mutex_);
        hwnd = hwnd_;
    }
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

void Win32AppHost::Dispatch() {
    std::deque<std::function<void()>> tasks;
    {
        std::lock_guard lock(mutex_);
        dispatchPosted_ = false;
        tasks.swap(queue_);
    }
    for (auto& task : tasks) {
        {
            std::lock_guard lock(mutex_);
            if (!hwnd_) return;   // đã Detach trong lúc chạy (ví dụ: đóng cửa sổ)
        }
        task();
    }
}
