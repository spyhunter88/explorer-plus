#pragma once
// Đường dẫn trong Core: UTF-8, dấu phân cách '/'.
// Platform chịu trách nhiệm chuyển đổi tại biên (Windows: '\\' <-> '/', thêm "\\?\").
// Xem docs/ARCHITECTURE.md §5 (QĐ-3).
//
// Dạng gốc (root) được nhận diện:
//   "/"                 (macOS)
//   "C:/"               (ổ đĩa Windows)
//   "//server/share/"   (UNC)
//
// Path KHÔNG tự so sánh không phân biệt hoa thường và KHÔNG chuẩn hoá Unicode.

#include <optional>
#include <string>
#include <string_view>

using Utf8 = std::string;

class Path {
public:
    Path() = default;
    explicit Path(Utf8 value) : value_(std::move(value)) {}

    const Utf8& Str() const noexcept { return value_; }
    bool Empty() const noexcept { return value_.empty(); }

    bool IsRoot() const;
    std::optional<Path> Parent() const;     // nullopt nếu là root hoặc không có parent
    std::string_view FileName() const;      // "" nếu là root
    Path Join(std::string_view name) const;

    friend bool operator==(const Path&, const Path&) = default;

private:
    Utf8 value_;
};

// Độ dài phần root của đường dẫn (0 nếu là đường dẫn tương đối).
size_t PathRootLength(std::string_view p) noexcept;

// Khoá so sánh mặc định: bỏ '/' thừa ở cuối (trừ root), giữ nguyên hoa/thường.
// Platform có thể làm mạnh hơn qua IFileSystem::PathKey (Windows: không phân biệt hoa thường).
Utf8 DefaultPathKey(const Path& path);

// `child` nằm BÊN TRONG `parent` (không tính chính nó). Cả hai là khoá (PathKey).
bool IsUnderKey(std::string_view child, std::string_view parent) noexcept;
