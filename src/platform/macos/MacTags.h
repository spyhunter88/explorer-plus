#pragma once
// Tag của Finder: đọc / ghi xattr "com.apple.metadata:_kMDItemUserTags" (plist mảng chuỗi "tên\nmàu") —
// cùng dữ liệu Finder và Spotlight dùng (kMDItemUserTags). Có I/O: chỉ gọi từ luồng nền.
#include <cstdint>
#include <vector>

#include "model/FsError.h"
#include "model/Path.h"

namespace macos {

// Màu theo đánh số của Finder: 0 không màu, 1 xám, 2 xanh lá, 3 tím, 4 xanh dương, 5 vàng, 6 đỏ, 7 cam.
struct FinderTag {
    Utf8 name;
    int  color = 0;
    friend bool operator==(const FinderTag&, const FinderTag&) = default;
};

std::vector<FinderTag> ReadTags(const Path& path);           // rỗng nếu không có tag / không đọc được
Result<void>           WriteTags(const Path& path, const std::vector<FinderTag>& tags);   // rỗng = xoá hết

// Bảy tag màu chuẩn theo thứ tự sidebar của Finder (Đỏ, Cam, Vàng, Xanh lá, Xanh dương, Tím, Xám), tên theo
// ngôn ngữ hệ thống (-[NSWorkspace fileLabels]). Gọi từ luồng nào cũng được.
std::vector<FinderTag> StandardTags();

} // namespace macos
