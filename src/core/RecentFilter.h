#pragma once
// Lọc danh sách "Gần đây" của hệ điều hành theo Cài đặt (file / thư mục, số mục, đường dẫn và đuôi file bỏ qua)
// và các mục người dùng đã bấm × để ẩn. Hàm thuần.

#include <string_view>
#include <vector>

#include "model/Path.h"
#include "ports/IEnvironment.h"   // KnownPlace

class IFileSystem;

enum class RecentShow { All = 0, FilesOnly = 1, FoldersOnly = 2 };

struct RecentRules {
    RecentShow        show = RecentShow::All;
    size_t            maxCount = 7;
    std::vector<Path> ignorePaths;   // ẩn chính nó và mọi thứ bên trong (đã mở rộng biến môi trường — việc của UI)
    Utf8              ignoreTypes;   // ".tmp; log, *.ini" — phân tách bởi ; , khoảng trắng; '*' bị bỏ
    std::vector<Path> hidden;        // mục bị ẩn từng cái
};

// ".tmp; log, *.INI" → {".tmp", ".log", ".ini"} (đã FoldCaseUtf8).
std::vector<Utf8> ParseTypeList(std::string_view text);

// Giữ thứ tự của `all`. So sánh đường dẫn bằng IFileSystem::PathKey; đuôi file không phân biệt hoa thường.
std::vector<KnownPlace> FilterRecent(const std::vector<KnownPlace>& all, const RecentRules& rules, const IFileSystem& fs);
