#pragma once
// IEnvironment cho Windows. Xem docs/ARCHITECTURE.md §12.

#include "ports/IEnvironment.h"

class Win32Environment final : public IEnvironment {
public:
    Path UserDataDirectory() const override;   // %APPDATA%\DualNativeFileManager
    Path HomeDirectory() const override;       // %USERPROFILE%

    // Home, Desktop, Downloads, Documents, Pictures, Music, Videos — tên theo ngôn ngữ Windows.
    // Cần COM (gọi trên luồng STA).
    std::vector<KnownPlace> KnownPlaces() const override;
    // Các ổ có ký tự (A:–Z:). Không hiện hộp thoại lỗi "ổ chưa sẵn sàng".
    std::vector<DriveInfo> Drives() const override;
    // Đọc các shortcut trong %APPDATA%\Microsoft\Windows\Recent (cùng nguồn với "Gần đây" của Explorer).
    std::vector<KnownPlace> RecentItems(size_t maxCount) const override;
    // Các thư mục trong "Quick access" của Explorer (đã ghim + hay dùng), đúng thứ tự Explorer hiện.
    // Rỗng nếu Shell không trả được (khi đó dùng KnownPlaces). Cần COM; gọi từ luồng nền.
    std::vector<KnownPlace> QuickAccess(size_t maxCount) const;
};
