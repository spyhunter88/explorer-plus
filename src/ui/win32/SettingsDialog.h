#pragma once
// Màn Cài đặt: bật/tắt các tính năng tích hợp với Windows và một số tuỳ chọn thao tác.
//
// Tích hợp Windows chỉ ghi vào HKCU\Software\Classes (tài khoản hiện tại, không cần quyền quản trị):
//   - Win+E: HKCU\...\CLSID\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\shell\opennewwindow\command
//     (ghi đè lệnh "mở cửa sổ mới" của This PC — cách các trình quản lý file khác thay Explorer cho Win+E).
//     Tắt = xoá khoá ghi đè → Win+E về lại Explorer. Khoá do ứng dụng khác để lại (đã gỡ) cũng xoá được.
//     Windows 11 mới bỏ qua khoá này, nên bật Win+E còn đăng ký tiến trình nền bắt phím (WinEAgent.h,
//     HKCU\...\Run\DualFileManager.WinE).
//   - Menu chuột phải "Mở bằng Dual File Manager" cho thư mục, ổ đĩa, nền thư mục.

#include <windows.h>

#include <string>

struct WinEStatus {
    enum class Kind { Explorer, ThisApp, OtherApp };
    Kind         kind = Kind::Explorer;
    std::wstring command;           // lệnh đang ghi đè (rỗng nếu Explorer)
    std::wstring exe;               // file thực thi trong lệnh
    bool         exeExists = true;
    bool         helperMissing = false;   // ThisApp nhưng tiến trình nền bắt Win+E chưa đăng ký
};

WinEStatus QueryWinE();
bool SetWinE(bool useThisApp, std::wstring& error);   // false: xoá ghi đè (về Explorer)
bool IsFolderMenuInstalled();
bool SetFolderMenu(bool install, std::wstring& error);
// "Replace default": mở thư mục / ổ đĩa (nháy đúp trên Desktop, trong Explorer, ShellExecute...) bằng app này.
// Đặt verb mặc định của HKCU\Software\Classes\{Directory,Drive}\shell thành verb "DualFileManager".
bool IsDefaultFileManager();
bool SetDefaultFileManager(bool on, std::wstring& error);

// Mục "Recent" ở sidebar: hiện gì và bao nhiêu mục.
inline constexpr int kRecentShowAll = 0, kRecentShowFiles = 1, kRecentShowFolders = 2;
inline constexpr int kRecentCountDefault = 7, kRecentCountMax = 20;

struct SettingsValues {
    bool confirmTrash = true;
    bool windowsFileDialogs = false;   // false: hộp thoại riêng của app; true: hộp thoại của Windows
    // Cột ở chế độ Chi tiết (cột Tên luôn hiện).
    bool showTypeColumn = true;
    bool showSizeColumn = true;
    bool showModifiedColumn = true;
    // Bỏ qua trong mục "Gần đây".
    std::wstring recentIgnorePaths;   // mỗi dòng một đường dẫn (ẩn chính nó và mọi thứ bên trong)
    std::wstring recentIgnoreTypes;   // ".tmp; .log"
    int          recentShow = kRecentShowAll;   // kRecentShow*
    int          recentCount = kRecentCountDefault;
    // Menu chuột phải: true = gọn kiểu Windows 11 (có "Show more options"); false = menu Explorer đầy đủ.
    bool         compactMenu = true;
};

// Hộp thoại modal. Tích hợp Windows áp dụng ngay khi bấm; `values` được cập nhật khi đóng.
void ShowSettingsDialog(HWND owner, SettingsValues& values);
