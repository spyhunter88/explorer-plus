#pragma once
// Màn Cài đặt: bật/tắt các tính năng tích hợp với Windows và một số tuỳ chọn thao tác.
//
// Tích hợp Windows chỉ ghi vào HKCU\Software\Classes (tài khoản hiện tại, không cần quyền quản trị):
//   - Win+E: HKCU\...\CLSID\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\shell\opennewwindow\command
//     (ghi đè lệnh "mở cửa sổ mới" của This PC — cách các trình quản lý file khác thay Explorer cho Win+E).
//     Tắt = xoá khoá ghi đè → Win+E về lại Explorer. Khoá do ứng dụng khác để lại (đã gỡ) cũng xoá được.
//     Windows 11 mới bỏ qua khoá này, nên bật Win+E còn đăng ký tiến trình nền bắt phím (WinEAgent.h,
//     HKCU\...\Run\ExplorerPlus.WinE).
//   - Menu chuột phải "Mở bằng ExplorerPlus" cho thư mục, ổ đĩa, nền thư mục.
//
// Thẻ Workspaces (bật/tắt tính năng, số tab tối đa, sắp xếp / bật / tắt / xoá từng workspace) và Taskbar
// (nhóm nào hiện trong jump list, danh sách thư mục riêng) chỉ sửa SettingsValues; MainWindow áp dụng khi đóng.
//
// Thẻ About chỉ hiển thị: phiên bản, ngày build, commit hash — lấy từ BuildInfo.h sinh lúc build
// (cmake/BuildInfo.cmake).

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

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
// Đặt verb mặc định của HKCU\Software\Classes\{Directory,Drive}\shell thành verb "ExplorerPlus".
bool IsDefaultFileManager();
// Gọi khi khởi động: chuyển dữ liệu (%APPDATA%) và tích hợp Windows (menu, mặc định, Win+E) của bản cũ tên
// "Dual File Manager" sang tên ExplorerPlus. Không làm gì nếu không còn dấu vết của bản cũ.
void MigrateLegacyInstall();
// Gỡ mọi tích hợp Windows mà app đã ghi (menu chuột phải, "Replace default", Win+E — chỉ khi Win+E đang trỏ
// tới app này — và tiến trình nền bắt Win+E). Dùng khi gỡ cài đặt: `ExplorerPlus.exe --unregister`.
void RemoveShellIntegration();
bool SetDefaultFileManager(bool on, std::wstring& error);

// Mục "Recent" ở sidebar: hiện gì và bao nhiêu mục.
inline constexpr int kRecentShowAll = 0, kRecentShowFiles = 1, kRecentShowFolders = 2;
inline constexpr int kRecentCountDefault = 7, kRecentCountMax = 20;
inline constexpr int kWorkspaceTabsLimit = 50;   // số tab tối đa của một workspace (Cài đặt: 1..50)

// Nhóm trong jump list của taskbar (bitmask, lưu ở session.txt).
inline constexpr uint32_t kJumpPinned = 1, kJumpWorkspaces = 2, kJumpQuickAccess = 4, kJumpShortcuts = 8;
inline constexpr uint32_t kJumpDefault = kJumpPinned | kJumpWorkspaces | kJumpShortcuts;

// Lệnh riêng của app trong menu chuột phải (bitmask, settings.txt `menuItems=`). Áp dụng cho menu gọn, các lệnh
// app thêm lên đầu menu Explorer đầy đủ, và menu vùng trống của thư mục. Open / Cut / Copy / Rename / Delete /
// Properties / "Show more options" luôn hiện. Bit mới thêm vào cuối; giá trị mặc định bật mọi bit (kể cả bit
// chưa có), nên lệnh mới hiện sẵn với người dùng cũ.
inline constexpr uint32_t kMenuNewTab = 1u << 0, kMenuOtherPane = 1u << 1, kMenuPinQuick = 1u << 2,
                          kMenuPinSidebar = 1u << 3, kMenuJumpList = 1u << 4, kMenuCopyPath = 1u << 5,
                          kMenuTerminal = 1u << 6, kMenuCompress = 1u << 7, kMenuExtract = 1u << 8;
inline constexpr int      kMenuItemCount = 9;   // số bit có công tắc trong Cài đặt (theo thứ tự trên)
inline constexpr uint32_t kMenuDefault = 0xFFFFFFFFu;

// Một workspace trong trang Cài đặt (sửa thứ tự, bật/tắt, xoá; tab không đổi ở đây).
struct SettingsWorkspace {
    uint64_t     id = 0;
    std::wstring name;
    size_t       tabCount = 0;
    bool         enabled = true;
};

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
    uint32_t     contextMenuItems = kMenuDefault;   // kMenu*: lệnh của app hiện trong menu chuột phải
    // Workspaces.
    bool                           workspacesEnabled = true;
    int                            workspaceMaxTabs = 20;
    std::vector<SettingsWorkspace> workspaces;   // thứ tự hiển thị; mục bị xoá không còn trong danh sách
    uint64_t                       nextWorkspaceId = 0;   // id >= giá trị này: tạo sau khi mở hộp thoại (giữ lại)
    // Jump list của taskbar.
    uint32_t                  jumpListSources = kJumpDefault;
    std::vector<std::wstring> jumpShortcuts;     // đường dẫn hiển thị ("D:\Projects")
};

// Hộp thoại modal. Tích hợp Windows áp dụng ngay khi bấm; `values` được cập nhật khi đóng.
// page: thẻ mở sẵn (0..7), -1: thẻ lần trước.
void ShowSettingsDialog(HWND owner, SettingsValues& values, int page = -1);
