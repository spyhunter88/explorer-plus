#pragma once
// Lưu/khôi phục phiên làm việc: tab của hai panel, panel đang hoạt động, vị trí cửa sổ.
// File văn bản UTF-8 trong IEnvironment::UserDataDirectory() (docs/ARCHITECTURE.md §12).

#include <windows.h>

#include <optional>
#include <vector>

#include "Settings.h"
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
    int                             viewMode = 0;         // MainWindow::ViewMode
    bool                            showExtensions = true;
    bool                            showPreview = false;
    float                           columns[3] = {0, 0, 0};   // (cũ) Tên / Kích thước / Ngày sửa — chỉ đọc
    float                           columnWidths[4] = {0, 0, 0, 0};   // theo id cột (MainWindow::Column); 0 = mặc định
    std::optional<std::vector<int>> columnOrder;              // id các cột đang hiện, theo thứ tự; nullopt = mặc định
    float                           previewWidth = 0;         // DIP; 0 = mặc định
    std::optional<uint32_t>         sidebarCollapsed;         // bitmask theo mục sidebar; nullopt = mặc định
    std::optional<WINDOWPLACEMENT>  placement;
    // Cài đặt dùng chung đọc được từ session.txt kiểu cũ (≤ 0.8.0, trước khi có settings.txt).
    // Chỉ dùng để chuyển đổi một lần; SaveSession không ghi phần này.
    SharedSettings                  legacy;
    bool                            hasLegacy = false;
};

Session LoadSession(const Path& file);
void    SaveSession(const Path& file, const Session& session);
