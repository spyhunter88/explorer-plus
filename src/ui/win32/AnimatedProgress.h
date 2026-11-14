#pragma once
// Thanh tiến độ tự vẽ, kiểu Windows 10: dải sáng chạy dọc phần đã xong liên tục (kể cả khi phần trăm
// chưa nhích), phần trăm trượt mượt tới giá trị mới, và chế độ "chưa biết tổng" (khối chạy qua lại).
// Thanh mặc định của Windows 11 phẳng, không có hiệu ứng này nên app tự vẽ.
//
// Dùng như control con thường: AnimatedProgress::Register() một lần, tạo cửa sổ lớp kClassName, rồi gửi:
//   PBM_SETPOS (0..1000), PBM_SETSTATE (PBST_NORMAL / PBST_PAUSED / PBST_ERROR), PBM_SETMARQUEE (bật/tắt).

#include <windows.h>

namespace animated_progress {

constexpr const wchar_t* kClassName = L"DualNativeFileManager.Progress";

void Register();

} // namespace animated_progress
