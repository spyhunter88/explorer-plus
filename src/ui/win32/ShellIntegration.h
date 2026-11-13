#pragma once
// Tích hợp Shell của Windows, chạy trên UI thread (COM STA):
//   - Menu chuột phải của Explorer cho các mục đang chọn
//   - Clipboard dạng file (CF_HDROP), tương thích copy/dán với Explorer
//   - Mở file bằng ứng dụng mặc định

#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "model/Path.h"

// Hiện menu ngữ cảnh của Explorer. Mọi mục phải cùng thư mục cha.
// `intercept(verb)` trả true nếu app tự xử lý verb đó (ví dụ "rename"); khi đó Shell không chạy lệnh.
void ShowShellContextMenu(HWND hwnd, const std::vector<Path>& items, POINT screenPoint, bool extended,
                          const std::function<bool(const std::wstring& verb)>& intercept);

// Window proc gọi hàm này trước tiên; trả true nếu thông điệp thuộc về menu Shell đang mở
// (submenu "Gửi tới", "Mở bằng"... cần IContextMenu2/3).
bool HandleShellMenuMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT* result);

struct ClipboardFiles {
    std::vector<Path> paths;
    bool              cut = false;
};

bool SetClipboardFiles(HWND hwnd, const std::vector<Path>& paths, bool cut);
bool SetClipboardText(HWND hwnd, const std::wstring& text);   // CF_UNICODETEXT
std::optional<ClipboardFiles> GetClipboardFiles(HWND hwnd);
