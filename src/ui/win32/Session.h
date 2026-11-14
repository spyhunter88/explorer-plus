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
    float                           columns[3] = {0, 0, 0};   // Tên / Kích thước / Ngày sửa (DIP); 0 = mặc định
    float                           previewWidth = 0;         // DIP; 0 = mặc định
    std::optional<uint32_t>         sidebarCollapsed;         // bitmask theo mục sidebar; nullopt = mặc định
    std::optional<WINDOWPLACEMENT>  placement;
};

Session LoadSession(const Path& file);
void    SaveSession(const Path& file, const Session& session);
