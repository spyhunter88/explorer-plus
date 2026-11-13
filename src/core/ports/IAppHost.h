#pragma once
// Port do ui/ hiện thực: đưa việc về UI thread và yêu cầu vẽ lại.
// Xem docs/ARCHITECTURE.md §4 (QĐ-2).

#include <functional>

class IAppHost {
public:
    virtual ~IAppHost() = default;

    // An toàn khi gọi từ mọi luồng. Task chạy trên UI thread theo thứ tự FIFO.
    //   Win: PostMessage(WM_APP_DISPATCH) + hàng đợi có mutex.
    //   Mac: dispatch_async(dispatch_get_main_queue(), ...).
    virtual void PostToUI(std::function<void()> task) = 0;

    // An toàn khi gọi từ mọi luồng. Gộp nhiều lần gọi thành một frame.
    virtual void RequestRender() = 0;
};
