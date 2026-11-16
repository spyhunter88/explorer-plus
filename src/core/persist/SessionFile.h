#pragma once
// Phiên làm việc của MỘT cửa sổ (session.txt): tab, panel đang hoạt động, vị trí, kiểu xem, cột.
// Cửa sổ đóng sau cùng thắng; dữ liệu dùng chung nằm ở settings.txt (persist/SharedSettings.h).
// Chỉ có mô hình + parse / serialize; đọc / ghi file ở ui/ (ui/win32/Session.h).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TabManager.h"   // PaneSide
#include "model/Path.h"
#include "persist/SharedSettings.h"

struct SessionTab {
    PaneSide side = PaneSide::Left;
    Path     path;
    bool     active = false;
};

// Vị trí cửa sổ khi không phóng to (pixel màn hình) + trạng thái hiển thị; ý nghĩa flags / showCmd do UI định.
struct WindowPlacement {
    uint32_t flags = 0;
    uint32_t showCmd = 0;
    int32_t  left = 0, top = 0, right = 0, bottom = 0;
};

struct Session {
    std::vector<SessionTab>         tabs;
    PaneSide                        activePane = PaneSide::Left;
    bool                            showHidden = false;
    bool                            dualPane = false;      // panel thứ hai là tuỳ chọn, mặc định tắt
    bool                            showSidebar = true;
    int                             viewMode = 0;          // ui: ViewMode
    bool                            showExtensions = true;
    bool                            showPreview = false;
    float                           columns[3] = {0, 0, 0};          // (cũ) Tên / Kích thước / Ngày sửa — chỉ đọc
    float                           columnWidths[4] = {0, 0, 0, 0};  // theo id cột; 0 = mặc định
    std::optional<std::vector<int>> columnOrder;                     // id các cột đang hiện; nullopt = mặc định
    float                           previewWidth = 0;                // DIP; 0 = mặc định
    std::optional<uint32_t>         sidebarCollapsed;                // bitmask mục sidebar; nullopt = mặc định
    std::optional<WindowPlacement>  placement;
    // Cài đặt dùng chung đọc được từ session.txt kiểu cũ (≤ 0.8.0, trước khi có settings.txt).
    // Chỉ dùng để chuyển đổi một lần; SerializeSession không ghi phần này.
    SharedSettings                  legacy;
    bool                            hasLegacy = false;
};

Session     ParseSession(std::string_view text);
std::string SerializeSession(const Session& s);

// Một dòng `tab=L,1,C:/a` (dùng chung cho session.txt và workspaces.txt). nullopt nếu sai định dạng.
std::optional<SessionTab> ParseSessionTab(std::string_view value);
std::string               SerializeSessionTab(const SessionTab& t);
