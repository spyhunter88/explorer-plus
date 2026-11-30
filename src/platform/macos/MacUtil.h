#pragma once
// Tiện ích dùng chung cho platform/macos: mã lỗi errno, thời gian, khoá so sánh, thư mục ảo, đọc / ghi file nhỏ.
// Header thuần C++ (không có Objective-C) để test và ui/ include được từ file .cpp.
// Xem docs/ARCHITECTURE.md §5, §7.
//
// Đường dẫn trong Core trên macOS chính là đường dẫn POSIX ("/Users/a/b"), UTF-8, không chuẩn hoá Unicode.
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>

#include "model/FsError.h"
#include "model/Path.h"

namespace macos {

// iconClass dành riêng (MacFileSystem đặt, MacIconProvider đọc). Cùng giá trị với win32 cho dễ đối chiếu.
constexpr uint32_t kIconClassOwn         = 0;   // cần icon riêng (.app, thư mục đặc biệt, ổ đĩa...)
constexpr uint32_t kIconClassFolder      = 1;
constexpr uint32_t kIconClassNoExtension = 2;

// ---------------------------------------------------------------------------
// Thư mục ảo (tương tự "This PC" của Windows). Không bắt đầu bằng '/' nên PathRootLength = 0 và
// Path::Parent() = nullopt. Mục bên trong mang TÊN = ĐƯỜNG DẪN ĐẦY ĐỦ (xem ChildPath).
//   "mac:computer"   — các volume đang gắn ("/", "/Volumes/USB"...)
//   "mac:tag:<tên>"  — mọi file có tag Finder này (Spotlight). '/' trong tên tag được viết thành "%2F".
// ---------------------------------------------------------------------------
inline constexpr std::string_view kVirtualPrefix = "mac:";
inline constexpr std::string_view kComputerPath  = "mac:computer";
inline constexpr std::string_view kTagPrefix     = "mac:tag:";

inline bool IsVirtual(const Path& p) { return p.Str().compare(0, kVirtualPrefix.size(), kVirtualPrefix) == 0; }
inline Path ComputerPath() { return Path(Utf8(kComputerPath)); }
inline bool IsComputer(const Path& p) { return p.Str() == kComputerPath; }
inline bool IsTagPath(const Path& p) { return p.Str().compare(0, kTagPrefix.size(), kTagPrefix) == 0; }
Path TagPath(std::string_view tag);
Utf8 TagOfPath(const Path& p);   // "" nếu không phải thư mục tag

// Đường dẫn của mục `name` trong thư mục `dir` (kể cả thư mục ảo: tên chính là đường dẫn đầy đủ).
inline Path ChildPath(const Path& dir, std::string_view name) {
    if (IsVirtual(dir)) return Path(Utf8(name));
    return dir.Join(name);
}

// ---------------------------------------------------------------------------
// Lỗi
// ---------------------------------------------------------------------------
FsErrorCode MapErrno(int err) noexcept;
FsError     MakeErrnoError(int err, const Path& path);
inline Unexpected<FsError> FailErrno(int err, const Path& path) {
    return Unexpected<FsError>{MakeErrnoError(err, path)};
}

// struct timespec (Unix) -> Unix time, đơn vị 100ns (FileEntry::modifiedTime).
inline int64_t TimespecToUnix100ns(const struct timespec& ts) noexcept {
    return static_cast<int64_t>(ts.tv_sec) * 10000000LL + static_cast<int64_t>(ts.tv_nsec) / 100;
}

// ---------------------------------------------------------------------------
// Chuỗi
// ---------------------------------------------------------------------------
// Khoá so sánh đường dẫn (IFileSystem::PathKey): bỏ '/' cuối, gập hoa/thường, chuẩn hoá Unicode dạng NFD —
// APFS / HFS+ mặc định không phân biệt hoa thường và không phân biệt dạng chuẩn hoá. Không I/O.
Utf8 PathKeyOf(const Path& path);
// Khoá tìm kiếm theo tên (ô tìm kiếm của panel — core/PaneSearch): chữ thường, bỏ dấu Latin ("bao cao" khớp
// "Báo Cáo", đ → d); chữ Hàn, Nhật, Trung giữ nguyên. Cùng quy tắc với win32::SearchKey. An toàn đa luồng.
Utf8 SearchKey(std::string_view nameUtf8);

// Khoá sắp xếp (memcmp được) giống Finder: không phân biệt hoa thường, dấu chỉ xét khi phần còn lại bằng
// nhau, dãy chữ số so như số ("file2" < "file10").
std::string SortKeyFor(std::string_view nameUtf8);

// Thư mục mang đuôi của bundle (.app, .framework...) được Finder hiện như một file.
bool     IsPackageName(std::string_view name) noexcept;
uint32_t IconClassFor(std::string_view name, bool directory, bool package) noexcept;

// ---------------------------------------------------------------------------
// File nhỏ (session.txt, settings.txt...)
// ---------------------------------------------------------------------------
bool ReadWholeFile(const Path& file, std::string& out);
// Ghi file tạm cùng thư mục rồi rename(): không bao giờ để lại file ghi dở.
bool WriteFileAtomic(const Path& file, std::string_view content);

} // namespace macos
