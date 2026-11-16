#pragma once
// Quy tắc chọn mục trong danh sách (bấm, Ctrl, Shift, chọn tất cả, kéo khung, phím mũi tên, gõ để nhảy).
// Hàm thuần: nhận view + vùng chọn hiện tại, trả vùng chọn mới; UI chỉ lo hình học (hàng nào dưới chuột,
// hàng nào nằm trong khung) rồi gọi TabManager::SetSelection. Xem docs/ARCHITECTURE.md §6.4.
//
// "row" = vị trí trong view.order (thứ tự hiển thị); "entry" = chỉ số trong snapshot->entries.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "TabManager.h"

std::optional<size_t> RowOfEntry(const DirectoryView& view, uint32_t entry);

// Bấm thường: chỉ chọn hàng này (anchor = focus = hàng này).
Selection SelectOnly(const DirectoryView& view, size_t row);
// Ctrl+bấm: đảo trạng thái hàng này, giữ phần còn lại.
Selection ToggleRow(const DirectoryView& view, const Selection& current, size_t row);
// Shift+bấm / Shift+mũi tên: chọn dải từ anchor tới hàng này. Anchor không còn hiển thị (bị lọc, đã xoá) →
// như bấm thường. extend = false → như bấm thường (chỉ dời focus).
Selection FocusRow(const DirectoryView& view, const Selection& current, size_t row, bool extend);
// Ctrl+A: mọi hàng đang hiển thị; giữ anchor / focus.
Selection SelectAllRows(const DirectoryView& view, const Selection& current);
// Esc: bỏ chọn, giữ focus (anchor = focus).
Selection ClearKeepFocus(const Selection& current);
// Kéo khung: `base` = vùng chọn trước khi kéo (tăng dần; rỗng nếu không giữ Ctrl/Shift), `inside` = entry
// các mục giao với khung theo thứ tự hiển thị. toggle (Ctrl): đảo trạng thái các mục trong khung.
// Focus = mục đầu tiên trong khung (khung rỗng: giữ `currentFocus`).
Selection ApplyMarquee(const std::vector<uint32_t>& base, const std::vector<uint32_t>& inside, bool toggle,
                       std::optional<uint32_t> currentFocus);

// Hàng đích khi dời focus `delta` hàng (mũi tên, PgUp/PgDn), kẹp trong danh sách. Chưa có focus: hàng đầu
// (delta > 0) hoặc hàng cuối. nullopt: danh sách rỗng.
std::optional<size_t> MoveTarget(const DirectoryView& view, const Selection& current, long delta);

// Gõ để nhảy: hàng đầu tiên (tính vòng từ focus) có tên bắt đầu bằng `foldedPrefix` (đã FoldCaseUtf8).
// restart = true (chữ đầu tiên của lần gõ mới): bắt đầu tìm từ hàng SAU focus, để gõ lại cùng một chữ thì
// nhảy sang mục kế tiếp; false (đang gõ tiếp): tìm từ chính hàng focus.
std::optional<size_t> TypeAheadRow(const DirectoryView& view, const Selection& current, std::string_view foldedPrefix,
                                   bool restart);
