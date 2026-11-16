#pragma once
// ILaneLock cho Windows: một named mutex cho mỗi ổ vật lý, dùng chung giữa mọi tiến trình ExplorerPlus
// của phiên đăng nhập (Local\). Tiến trình giữ khoá bị kết thúc đột ngột → Windows trả WAIT_ABANDONED cho
// người chờ kế tiếp, coi như giành được.

#include <windows.h>

#include <map>
#include <mutex>
#include <string>

#include "ports/ILaneLock.h"

class Win32LaneLock final : public ILaneLock {
public:
    Win32LaneLock() = default;
    ~Win32LaneLock() override;
    Win32LaneLock(const Win32LaneLock&) = delete;
    Win32LaneLock& operator=(const Win32LaneLock&) = delete;

    bool TryAcquire(const Utf8& key, std::chrono::milliseconds wait) override;
    void Release(const Utf8& key) override;

    // Tên mutex của một lane (để test): Local\ExplorerPlus.Lane.<FNV-1a 64 bit của key, hex>.
    static std::wstring MutexName(const Utf8& key);

private:
    HANDLE HandleFor(const Utf8& key);

    std::mutex               mutex_;
    std::map<Utf8, HANDLE>   handles_;
};
