#pragma once
// Hộp thoại trùng tên của chế độ "hộp thoại riêng" (Cài đặt → File operations).
// Hiện hai mục cạnh nhau — mục đang copy/di chuyển và mục đã có ở đích — với icon, kích thước, ngày sửa,
// đánh dấu bên nào mới hơn / lớn hơn, để người dùng quyết định Thay thế / Giữ cả hai / Bỏ qua.

#include <windows.h>

#include "JobQueue.h"

// Modal. Đóng hộp thoại (Esc, ✕) = huỷ cả job.
//   avoid:    cửa sổ không được che (hộp thoại tiến độ) — hộp thoại này tự xếp lên trên nó.
//   openHwnd: nếu khác null, nhận HWND của hộp thoại trong lúc nó mở (và null khi đóng) để hộp thoại
//             tiến độ hiện sau cũng biết tránh chỗ.
ConflictDecision ShowNameConflictDialog(HWND owner, const Path& source, const Path& target, JobType type,
                                        HWND avoid = nullptr, HWND* openHwnd = nullptr);
