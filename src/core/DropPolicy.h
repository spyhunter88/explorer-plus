#pragma once
// Kéo-thả: chọn hiệu ứng (copy / di chuyển / liên kết / cấm) giống Explorer. Hàm thuần — UI đổi phím và
// DROPEFFECT_* của OLE sang / từ các kiểu dưới đây.

#include <cstdint>
#include <vector>

#include "model/Path.h"

class IFileSystem;

enum class DropEffect : uint8_t { None = 0, Copy = 1, Move = 2, Link = 4 };

struct DropQuery {
    bool     ctrl = false, shift = false, alt = false;   // phím đang giữ
    uint8_t  allowed = 0;                                 // bitmask DropEffect nguồn kéo cho phép
};

// `targetDir` rỗng = thả vào mục "Đã ghim" (ghim thư mục, không copy/move): Link nếu được, không thì Copy —
// không bao giờ Move (nguồn như Explorer sẽ xoá file gốc khi nhận Move).
// Còn lại: Ctrl → Copy, Shift → Move, Alt → Copy; không giữ phím: cùng ổ → Move, khác ổ → Copy. Thả vào chính
// nó / thư mục con của nó → None; di chuyển vào đúng thư mục đang chứa → None. Hiệu ứng muốn mà nguồn không cho
// → Copy, rồi Move. So sánh đường dẫn bằng IFileSystem::PathKey (thuần, gọi được trên UI thread).
DropEffect DecideDropEffect(const Path& targetDir, const std::vector<Path>& sources, const DropQuery& query,
                            const IFileSystem& fs);
