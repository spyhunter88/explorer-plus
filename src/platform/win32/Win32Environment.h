#pragma once
// IEnvironment cho Windows. Xem docs/ARCHITECTURE.md §12.

#include "ports/IEnvironment.h"

#include <string>
#include <string_view>

class Win32Environment final : public IEnvironment {
public:
    // Thứ tự ưu tiên: $EXPLORERPLUS_DATA_DIR → file kDataDirConfigFile cạnh exe (bản portable) →
    // %APPDATA%\ExplorerPlus.
    Path UserDataDirectory() const override;
    // File cấu hình thư mục dữ liệu, đặt cạnh ExplorerPlus.exe. Dòng đầu không trống (bỏ dòng '#') là đường dẫn:
    // tuyệt đối, hoặc tương đối so với thư mục exe; file trống = chính thư mục exe.
    static constexpr const wchar_t* kDataDirConfigFile = L"ExplorerPlus.datadir";
    // Phân tích nội dung file cấu hình (UTF-8). Trả Path rỗng nếu đường dẫn không hợp lệ.
    static Path ResolveDataDirConfig(const std::wstring& exeDir, std::string_view config);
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
