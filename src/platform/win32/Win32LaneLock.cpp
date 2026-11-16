#include "win32/Win32LaneLock.h"

#include <cstdio>

Win32LaneLock::~Win32LaneLock() {
    for (auto& [key, h] : handles_) CloseHandle(h);
}

std::wstring Win32LaneLock::MutexName(const Utf8& key) {
    // physicalId có thể chứa '\' ("\\.\PhysicalDrive0") — không hợp lệ trong tên đối tượng sau "Local\".
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : key) {
        h ^= c;
        h *= 1099511628211ull;
    }
    wchar_t name[64];
    swprintf_s(name, L"Local\\ExplorerPlus.Lane.%016llx", static_cast<unsigned long long>(h));
    return name;
}

HANDLE Win32LaneLock::HandleFor(const Utf8& key) {
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(key); it != handles_.end()) return it->second;
    HANDLE h = CreateMutexW(nullptr, FALSE, MutexName(key).c_str());
    if (h) handles_.emplace(key, h);
    return h;
}

bool Win32LaneLock::TryAcquire(const Utf8& key, std::chrono::milliseconds wait) {
    HANDLE h = HandleFor(key);
    if (!h) return true;   // không tạo được mutex: không chặn thao tác của người dùng
    const DWORD r = WaitForSingleObject(h, static_cast<DWORD>(wait.count()));
    return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
}

void Win32LaneLock::Release(const Utf8& key) {
    HANDLE h = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (auto it = handles_.find(key); it != handles_.end()) h = it->second;
    }
    if (h) ReleaseMutex(h);
}
