#pragma once
// Khoá liên tiến trình cho một lane của JobQueue (một ổ vật lý đích). Xem docs/ARCHITECTURE.md §9 (QĐ-5).
//
// Mỗi cửa sổ là một tiến trình có JobQueue riêng; không có khoá này thì hai cửa sổ cùng copy vào một HDD
// sẽ chạy song song. JobQueue giữ khoá của lane trong suốt một job (không giữ khi chạy bằng RunNow).

#include <chrono>

#include "model/Path.h"

class ILaneLock {
public:
    virtual ~ILaneLock() = default;

    // Chờ tối đa `wait` để giành lane `key`. true = đã giữ; phải gọi Release(key) trên CÙNG luồng.
    // JobQueue gọi lặp với `wait` ngắn để còn kiểm tra huỷ / RunNow / tắt giữa các lần chờ.
    virtual bool TryAcquire(const Utf8& key, std::chrono::milliseconds wait) = 0;
    virtual void Release(const Utf8& key) = 0;
};
