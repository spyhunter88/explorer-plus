#pragma once
// Chỉ chạy một instance (docs/ARCHITECTURE.md §12).
// Instance thứ hai gửi các đường dẫn tham số sang cửa sổ của instance đầu (WM_COPYDATA) rồi thoát.

#include <windows.h>

#include <string>
#include <vector>

class SingleInstance {
public:
    static constexpr ULONG_PTR kOpenPathsMessage = 0x444E464D;   // "DNFM"

    // true nếu đây là instance đầu tiên.
    bool Acquire();
    // Gửi đường dẫn tới cửa sổ của instance đầu. true nếu gửi được.
    static bool ForwardToPrimary(const wchar_t* windowClass, const std::vector<std::wstring>& paths);
    // Giải mã dữ liệu WM_COPYDATA nhận được.
    static std::vector<std::wstring> DecodePaths(const COPYDATASTRUCT& data);

    ~SingleInstance();

private:
    HANDLE mutex_ = nullptr;
};
