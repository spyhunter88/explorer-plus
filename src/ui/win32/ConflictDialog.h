#pragma once
// Hộp thoại trùng tên của chế độ "hộp thoại riêng" (Cài đặt → File operations).
// Hiện hai mục cạnh nhau — mục đang copy/di chuyển và mục đã có ở đích — với icon, kích thước, ngày sửa,
// đánh dấu bên nào mới hơn / lớn hơn, để người dùng quyết định Thay thế / Giữ cả hai / Bỏ qua.

#include <windows.h>

#include "JobQueue.h"

// Modal. Đóng hộp thoại (Esc, ✕) = huỷ cả job.
ConflictDecision ShowNameConflictDialog(HWND owner, const Path& source, const Path& target, JobType type);
