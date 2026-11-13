#include "Win32SingleInstance.h"

bool SingleInstance::Acquire() {
    // "Local\": mỗi phiên đăng nhập một instance.
    mutex_ = CreateMutexW(nullptr, TRUE, L"Local\\DualNativeFileManager.SingleInstance");
    return mutex_ && GetLastError() != ERROR_ALREADY_EXISTS;
}

SingleInstance::~SingleInstance() {
    if (mutex_) {
        ReleaseMutex(mutex_);
        CloseHandle(mutex_);
    }
}

bool SingleInstance::ForwardToPrimary(const wchar_t* windowClass, const std::vector<std::wstring>& paths) {
    HWND primary = nullptr;
    // Instance đầu có thể đang khởi động: chờ cửa sổ xuất hiện tối đa ~2 giây.
    for (int i = 0; i < 40 && !primary; ++i) {
        primary = FindWindowW(windowClass, nullptr);
        if (!primary) Sleep(50);
    }
    if (!primary) return false;

    // Danh sách đường dẫn, phân tách bằng '\0'.
    std::wstring payload;
    for (const auto& p : paths) {
        payload += p;
        payload.push_back(L'\0');
    }
    COPYDATASTRUCT data{};
    data.dwData = kOpenPathsMessage;
    data.cbData = static_cast<DWORD>(payload.size() * sizeof(wchar_t));
    data.lpData = payload.data();

    DWORD_PTR result = 0;
    SendMessageTimeoutW(primary, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, 3000, &result);
    if (IsIconic(primary)) ShowWindow(primary, SW_RESTORE);
    SetForegroundWindow(primary);
    return true;
}

std::vector<std::wstring> SingleInstance::DecodePaths(const COPYDATASTRUCT& data) {
    std::vector<std::wstring> out;
    if (data.dwData != kOpenPathsMessage || !data.lpData) return out;
    const auto* p = static_cast<const wchar_t*>(data.lpData);
    const size_t n = data.cbData / sizeof(wchar_t);
    size_t start = 0;
    for (size_t i = 0; i < n; ++i) {
        if (p[i] == L'\0') {
            if (i > start) out.emplace_back(p + start, i - start);
            start = i + 1;
        }
    }
    return out;
}
