#pragma once
// Lưu/khôi phục phiên làm việc: tab của hai panel, panel đang hoạt động, vị trí cửa sổ.
// File văn bản UTF-8 trong IEnvironment::UserDataDirectory() (docs/ARCHITECTURE.md §12).

#include <windows.h>

#include <optional>
#include <vector>

#include "TabManager.h"

struct SessionTab {
    PaneSide side = PaneSide::Left;
    Path     path;
    bool     active = false;
};

struct Session {
    std::vector<SessionTab>         tabs;
    PaneSide                        activePane = PaneSide::Left;
    bool                            showHidden = false;
    bool                            dualPane = false;      // panel thứ hai là tuỳ chọn, mặc định tắt
    bool                            showSidebar = true;
    std::vector<Path>               pinned;               // thư mục ghim vào "Truy cập nhanh"
    int                             viewMode = 0;         // MainWindow::ViewMode
    bool                            showExtensions = true;
    bool                            showPreview = false;
    bool                            confirmTrash = true;      // hỏi trước khi chuyển vào Thùng rác
    bool                            windowsFileDialogs = false;   // copy/move/xoá bằng hộp thoại của Windows
    float                           columns[3] = {0, 0, 0};   // (cũ) Tên / Kích thước / Ngày sửa — chỉ đọc
    float                           columnWidths[4] = {0, 0, 0, 0};   // theo id cột (MainWindow::Column); 0 = mặc định
    std::optional<std::vector<int>> columnOrder;              // id các cột đang hiện, theo thứ tự; nullopt = mặc định
    std::vector<Path>               recentHidden;             // mục "Gần đây" người dùng bấm × để ẩn
    std::vector<Utf8>               recentIgnorePaths;        // Cài đặt: ẩn mục nằm trong các đường dẫn này
    Utf8                            recentIgnoreTypes;        // Cài đặt: ".tmp; .log" — ẩn file có đuôi này
    int                             recentShow = 0;           // Cài đặt: 0 = tất cả, 1 = chỉ file, 2 = chỉ thư mục
    int                             recentCount = 7;          // Cài đặt: số mục "Gần đây" (1..20)
    bool                            compactMenu = true;          // Cài đặt: menu chuột phải kiểu Windows 11 (false: menu Explorer đầy đủ)
    bool                            workspacesEnabled = true;    // Cài đặt: mục Workspaces ở sidebar + nút lưu trên thanh tab
    int                             workspaceMaxTabs = 20;       // Cài đặt: số tab tối đa của một workspace (1..50)
    uint32_t                        jumpListSources = 0xB;       // Cài đặt: bitmask kJump* (SettingsDialog.h)
    std::vector<Path>               jumpShortcuts;               // danh sách riêng trong jump list của taskbar
    float                           previewWidth = 0;         // DIP; 0 = mặc định
    std::optional<uint32_t>         sidebarCollapsed;         // bitmask theo mục sidebar; nullopt = mặc định
    std::optional<WINDOWPLACEMENT>  placement;
};

Session LoadSession(const Path& file);
void    SaveSession(const Path& file, const Session& session);
