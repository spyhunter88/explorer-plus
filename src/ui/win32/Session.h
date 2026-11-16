#pragma once
// Đọc / ghi session.txt (phiên làm việc của MỘT cửa sổ) trong IEnvironment::UserDataDirectory().
// Mô hình và định dạng nằm ở Core: persist/SessionFile.h. Xem docs/ARCHITECTURE.md §12.

#include <windows.h>

#include "persist/SessionFile.h"

Session LoadSession(const Path& file);   // file chưa có / không đọc được: phiên mặc định
void    SaveSession(const Path& file, const Session& session);

inline WINDOWPLACEMENT ToWin32(const WindowPlacement& p) {
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    wp.flags = p.flags;
    wp.showCmd = p.showCmd;
    wp.rcNormalPosition = RECT{p.left, p.top, p.right, p.bottom};
    return wp;
}

inline WindowPlacement FromWin32(const WINDOWPLACEMENT& wp) {
    WindowPlacement p;
    p.flags = wp.flags;
    p.showCmd = wp.showCmd;
    p.left = wp.rcNormalPosition.left;
    p.top = wp.rcNormalPosition.top;
    p.right = wp.rcNormalPosition.right;
    p.bottom = wp.rcNormalPosition.bottom;
    return p;
}
