#pragma once
// Cửa sổ tiến độ khi người dùng đóng cửa sổ chính lúc còn thao tác file đang chạy và chọn
// "Chạy tiếp ở nền": cửa sổ chính bị ẩn, cửa sổ nhỏ này (có nút trên taskbar) hiện tiến độ tổng,
// cho tạm dừng / huỷ. Tiến trình chỉ thoát khi mọi thao tác xong (MainWindow quyết định).

#include <windows.h>

#include <functional>
#include <vector>

#include "JobQueue.h"

class BackgroundProgress {
public:
    struct Callbacks {
        std::function<void(bool pause)> pause;   // tạm dừng / chạy tiếp mọi job
        std::function<void()>           cancelAll;
    };

    BackgroundProgress() = default;
    ~BackgroundProgress() { Destroy(); }

    BackgroundProgress(const BackgroundProgress&) = delete;
    BackgroundProgress& operator=(const BackgroundProgress&) = delete;

    bool Create(Callbacks callbacks);
    void Destroy();
    HWND Hwnd() const { return hwnd_; }
    // shellOps: số thao tác đang chạy bằng hộp thoại Windows (không có tiến độ chi tiết).
    void Update(const std::vector<JobProgress>& jobs, size_t shellOps);

private:
    static INT_PTR CALLBACK Proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp);

    HWND      hwnd_ = nullptr;
    Callbacks callbacks_;
    bool      paused_ = false;
};
