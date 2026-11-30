#pragma once
// Cài đặt và dữ liệu DÙNG CHUNG cho mọi cửa sổ (settings.txt). Xem docs/ARCHITECTURE.md §11.1, §12.
// Chỉ có mô hình + parse / serialize; đọc, ghi trong khoá liên tiến trình và báo các cửa sổ khác ở ui/
// (ui/win32/Settings.h).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "model/Path.h"

struct SharedSettings {
    bool              confirmTrash = true;          // hỏi trước khi chuyển vào Thùng rác
    bool              windowsFileDialogs = false;   // copy/move/xoá bằng hộp thoại của hệ điều hành
    bool              compactMenu = true;           // menu chuột phải kiểu Windows 11
    uint32_t          contextMenuItems = 0xFFFFFFFFu;   // bitmask lệnh app trong menu chuột phải (ui: kMenu*)
    std::vector<Utf8> recentIgnorePaths;            // ẩn mục Gần đây nằm trong các đường dẫn này (chưa mở rộng %VAR%)
    Utf8              recentIgnoreTypes;            // ".tmp; .log"
    int               recentShow = 0;               // 0 = tất cả, 1 = chỉ file, 2 = chỉ thư mục
    int               recentCount = 7;              // 1..20
    bool              workspacesEnabled = true;
    int               workspaceMaxTabs = 20;        // 1..50
    int               searchDepth = 3;              // ô tìm kiếm của panel: số cấp thư mục con (0..99); -1 = mọi cấp
    uint32_t          jumpListSources = 0xB;        // bitmask nhóm jump list (ui: kJump*)
    std::vector<Path> jumpShortcuts;
    std::vector<Path> pinned;                       // thư mục ghim ở sidebar
    std::vector<Path> recentHidden;                 // mục Gần đây người dùng bấm × để ẩn

    // Đọc một khoá. false: khoá không thuộc cài đặt dùng chung. Dùng cho settings.txt và để chuyển đổi
    // session.txt kiểu cũ (≤ 0.8.0).
    bool ParseKey(std::string_view key, const std::string& value);
};

std::string    SerializeSharedSettings(const SharedSettings& s);
SharedSettings ParseSharedSettings(std::string_view text);
