#pragma once
// Đọc / ghi settings.txt — cài đặt và dữ liệu DÙNG CHUNG cho mọi cửa sổ (%APPDATA%\ExplorerPlus\settings.txt).
// Mô hình và định dạng nằm ở Core: persist/SharedSettings.h. Xem docs/ARCHITECTURE.md §11.1, §12.
//
// Mỗi cửa sổ là một tiến trình. session.txt chỉ giữ bố cục riêng của cửa sổ (tab, vị trí, kiểu xem) và
// cửa sổ đóng sau cùng thắng. Những gì người dùng mong thấy ở MỌI cửa sổ (cài đặt, thư mục ghim, mục Gần đây
// đã ẩn, jump list) nằm ở đây: mỗi thay đổi đọc lại file → sửa đúng phần đổi → ghi → báo các cửa sổ khác,
// nên không cửa sổ nào ghi đè thay đổi của cửa sổ khác bằng bản cũ trong bộ nhớ.

#include <windows.h>

#include <functional>

#include "persist/FileUsage.h"
#include "persist/FolderPrefs.h"
#include "persist/SharedSettings.h"

// false (và `out` giữ nguyên): file chưa tồn tại hoặc không đọc được.
bool ReadSharedSettings(const Path& file, SharedSettings& out);
void WriteSharedSettings(const Path& file, const SharedSettings& s);

// Đọc lại file (mới nhất trên đĩa) → edit → ghi, trong named mutex (hai cửa sổ không ghi chồng nhau).
// File chưa có: bắt đầu từ `fallback`. Trả về bản vừa ghi.
SharedSettings UpdateSharedSettings(const Path& file, const SharedSettings& fallback,
                                    const std::function<void(SharedSettings&)>& edit);

// --- folders.txt — thiết lập theo từng thư mục (kiểu sắp xếp), cũng dùng chung mọi cửa sổ ---
// Cùng cách làm như settings.txt: mỗi thay đổi đọc lại file → sửa → ghi, trong khoá liên tiến trình riêng.
FolderPrefs LoadFolderPrefs(const Path& file, const PathKeyFn& key);
FolderPrefs UpdateFolderPrefs(const Path& file, const PathKeyFn& key,
                              const std::function<void(FolderPrefs&)>& edit);

// --- usage.txt — các file đã mở từ app (Tìm nhanh, Ctrl+F), dùng chung mọi cửa sổ ---
FileUsage LoadFileUsage(const Path& file, const PathKeyFn& key);
FileUsage UpdateFileUsage(const Path& file, const PathKeyFn& key, const std::function<void(FileUsage&)>& edit);
// Báo mọi cửa sổ của app (trừ `self`) đọc lại settings.txt (và folders.txt).
extern const UINT kSettingsChangedMessage;
void BroadcastSettingsChanged(HWND self, const wchar_t* windowClass);
