#pragma once
// Jump list của nút taskbar (chuột phải nút app trên taskbar, hoặc kéo lên): các nhóm thư mục / workspace
// mở bằng một cú bấm. Xem docs/ARCHITECTURE.md §11.2.
//
// Mỗi mục là một lối tắt tới chính file .exe kèm tham số (đường dẫn thư mục, hoặc --workspace=<id>), nên bấm
// vào mở một cửa sổ mới, giống "Open with Dual File Manager". Chạy trên UI thread (COM STA).

#include <windows.h>

#include <string>
#include <vector>

struct JumpItem {
    std::wstring title;
    std::wstring arguments;   // dòng tham số truyền cho .exe
    std::wstring tooltip;
    bool         folderIcon = true;   // false: icon của app (workspace)
};

struct JumpCategory {
    std::wstring          name;
    std::vector<JumpItem> items;
};

// Dựng lại toàn bộ jump list. `removed` nhận tham số của các mục người dùng đã gỡ khỏi jump list (Windows
// cấm thêm lại chúng trong lần dựng này — các mục đó tự bị bỏ qua). Trả false nếu Windows từ chối.
bool UpdateJumpList(const std::vector<JumpCategory>& categories, std::vector<std::wstring>& removed);
// Xoá các nhóm riêng của app (giữ nguyên mục ghim của Windows).
void ClearJumpList();

// Tham số dòng lệnh an toàn cho một đường dẫn ("C:\" → "C:\\" để dấu " không bị thoát).
std::wstring QuoteArgument(std::wstring path);
