#pragma once
// Cài đặt và dữ liệu DÙNG CHUNG cho mọi cửa sổ: %APPDATA%\ExplorerPlus\settings.txt.
// Xem docs/ARCHITECTURE.md §11.1, §12.
//
// Mỗi cửa sổ là một tiến trình. session.txt chỉ giữ bố cục riêng của cửa sổ (tab, vị trí, kiểu xem) và
// cửa sổ đóng sau cùng thắng. Những gì người dùng mong thấy ở MỌI cửa sổ (cài đặt, thư mục ghim, mục Gần đây
// đã ẩn, jump list) nằm ở đây: mỗi thay đổi đọc lại file → sửa đúng phần đổi → ghi → báo các cửa sổ khác,
// nên không cửa sổ nào ghi đè thay đổi của cửa sổ khác bằng bản cũ trong bộ nhớ.

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "model/Path.h"

struct SharedSettings {
    bool              confirmTrash = true;          // hỏi trước khi chuyển vào Thùng rác
    bool              windowsFileDialogs = false;   // copy/move/xoá bằng hộp thoại của Windows
    bool              compactMenu = true;           // menu chuột phải kiểu Windows 11
    uint32_t          contextMenuItems = 0xFFFFFFFFu;   // bitmask kMenu* (SettingsDialog.h): lệnh app trong menu chuột phải
    std::vector<Utf8> recentIgnorePaths;            // ẩn mục Gần đây nằm trong các đường dẫn này
    Utf8              recentIgnoreTypes;            // ".tmp; .log"
    int               recentShow = 0;               // 0 = tất cả, 1 = chỉ file, 2 = chỉ thư mục
    int               recentCount = 7;              // 1..20
    bool              workspacesEnabled = true;
    int               workspaceMaxTabs = 20;        // 1..50
    uint32_t          jumpListSources = 0xB;        // bitmask kJump* (SettingsDialog.h)
    std::vector<Path> jumpShortcuts;
    std::vector<Path> pinned;                       // thư mục ghim ở sidebar
    std::vector<Path> recentHidden;                 // mục Gần đây người dùng bấm × để ẩn

    // Đọc một khoá kiểu `key=value`. false: khoá không thuộc cài đặt dùng chung.
    // Dùng chung cho settings.txt và để chuyển đổi từ session.txt kiểu cũ (≤ 0.8.0).
    bool ParseKey(std::string_view key, const std::string& value);
};

std::string    SerializeSharedSettings(const SharedSettings& s);
SharedSettings ParseSharedSettings(std::string_view text);

// false (và `out` giữ nguyên): file chưa tồn tại hoặc không đọc được.
bool ReadSharedSettings(const Path& file, SharedSettings& out);
void WriteSharedSettings(const Path& file, const SharedSettings& s);

// Đọc lại file (mới nhất trên đĩa) → edit → ghi, trong named mutex (hai cửa sổ không ghi chồng nhau).
// File chưa có: bắt đầu từ `fallback`. Trả về bản vừa ghi.
SharedSettings UpdateSharedSettings(const Path& file, const SharedSettings& fallback,
                                    const std::function<void(SharedSettings&)>& edit);

// Báo mọi cửa sổ của app (trừ `self`) đọc lại settings.txt.
extern const UINT kSettingsChangedMessage;
void BroadcastSettingsChanged(HWND self, const wchar_t* windowClass);
