#pragma once
// Tiện ích dùng chung cho platform/win32: chuyển đổi UTF-8 <-> UTF-16, đường dẫn, mã lỗi.
// Xem docs/ARCHITECTURE.md §5.

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "model/FsError.h"
#include "model/Path.h"

namespace win32 {

// iconClass dành riêng (Win32FileSystem đặt, Win32IconProvider đọc).
constexpr uint32_t kIconClassOwn         = 0;   // cần icon riêng (exe, lnk, thư mục tuỳ biến...)
constexpr uint32_t kIconClassFolder      = 1;
constexpr uint32_t kIconClassNoExtension = 2;

std::wstring Widen(std::string_view utf8);
Utf8         Narrow(std::wstring_view utf16);

// "C:/a/b"  -> "\\?\C:\a\b"        "//srv/share/x" -> "\\?\UNC\srv\share\x"
// Dùng cho API file (CreateFileW, FindFirstFileExW...) để vượt giới hạn MAX_PATH.
std::wstring ToNativePath(const Path& path);

// "C:/a/b"  -> "C:\a\b"            "//srv/share/x" -> "\\srv\share\x"
// Dùng cho Shell API (không hiểu tiền tố "\\?\").
std::wstring ToShellPath(const Path& path);

// Khoá so sánh đường dẫn (IFileSystem::PathKey): bỏ '/' cuối, chữ hoa theo bảng bất biến — NTFS không
// phân biệt hoa thường. Không I/O.
Utf8 PathKeyOf(const Path& path);
// Khoá tìm kiếm theo tên (Tìm nhanh, ô tìm kiếm của panel — core/QuickMatch, core/PaneSearch): chữ thường, bỏ dấu
// Latin ("bao cao" khớp "Báo Cáo", đ → d). Chữ Hàn, Nhật, Trung giữ nguyên (xem Win32Util.cpp). Không I/O,
// an toàn đa luồng.
Utf8 SearchKey(std::string_view utf8);
Utf8 SearchKey(std::wstring_view utf16);

// Ngược lại của hai hàm trên.
Path FromNativePath(std::wstring_view native);

// Đọc cả file (nhỏ: session.txt, settings.txt...). false nếu không mở được.
bool ReadWholeFile(const Path& file, std::string& out);
// Ghi file tạm rồi thay thế (MoveFileEx): không bao giờ để lại file ghi dở khi mất điện / tiến trình bị giết.
bool WriteFileAtomic(const Path& file, std::string_view content);

FsErrorCode MapError(DWORD error) noexcept;
FsError     MakeError(DWORD error, const Path& path);

inline Unexpected<FsError> Fail(DWORD error, const Path& path) {
    return Unexpected<FsError>{MakeError(error, path)};
}

// FILETIME (100ns từ 1601) -> Unix time, đơn vị 100ns.
int64_t FileTimeToUnix100ns(const FILETIME& ft) noexcept;

// reparseTag: tag của reparse point (WIN32_FIND_DATAW::dwReserved0, hoặc ReparseTagOf). EntryFlag_Symlink chỉ
// được gắn cho liên kết tên (symlink, junction — IsReparseTagNameSurrogate); reparse point khác (file đám mây,
// dedup...) là file/thư mục bình thường. Không biết tag (0) → coi là liên kết (an toàn: không đi vào trong).
uint16_t FlagsFromAttributes(DWORD attributes, DWORD reparseTag = 0) noexcept;

// Thư mục đồng bộ cloud (Cloud Files API) của người dùng hiện tại: OneDrive, Google Drive (chế độ Mirror), Dropbox,
// ownCloud, điện thoại nối qua Phone Link ("CrossDevice")... Đọc registry
// (HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\SyncRootManager\*\UserSyncRoots): không chạm ổ đĩa,
// không gọi provider. Không kiểm tra thư mục còn tồn tại.
struct SyncRoot {
    Path path;
    Utf8 displayName;   // "Hoài Linh's S25 Ultra", "OneDrive - Personal"...
    Utf8 providerId;    // phần đầu tên khoá: "CrossDevice", "OneDrive", "ownCloud"...
    Utf8 namespaceClsid;   // "{96ADD616-...}" (chữ hoa): mục của nó trong khung điều hướng Explorer, nếu có
};
std::vector<SyncRoot> ReadSyncRoots();
// Mục cấp cao nhất của khung điều hướng Explorer có đường dẫn thật (cùng cấp với This PC): điện thoại qua
// Phone Link, OneDrive... Đọc Desktop\NameSpace của HKCU và HKLM, chỉ lấy mục đang ghim
// (System.IsPinnedToNameSpaceTree ≠ 0) và có Instance\InitPropertyBag\TargetFolderPath. Không chạm ổ đĩa.
struct NavigationPaneFolder {
    Utf8 clsid;          // chữ hoa
    Path target;
    Utf8 displayName;
    int  sortOrder = 0;  // SortOrderIndex: Explorer xếp tăng dần (This PC ≈ 0x50)
};
std::vector<NavigationPaneFolder> ReadNavigationPaneFolders();
// Khoá (PathKeyOf) của thư mục đồng bộ chứa `pathKey` (một PathKeyOf), "" nếu không thuộc thư mục nào. Bảng đọc
// từ ReadSyncRoots, giữ trong bộ nhớ và đọc lại sau mỗi 30 giây; an toàn đa luồng, gọi được trên UI thread.
Utf8 SyncRootKeyOf(std::string_view pathKey);
// Vùng I/O (IFileSystem::IoDomain) của thư mục đồng bộ: "cloud:" + khoá.
inline constexpr std::string_view kCloudDomainPrefix = "cloud:";

// Tag reparse point của đường dẫn native (không theo liên kết). nullopt: không đọc được.
// Mục không phải reparse point trả 0.
std::optional<DWORD> ReparseTagOf(const std::wstring& native);

// "This PC" (My Computer) dưới dạng đường dẫn ảo: chính là tên phân tích của Shell nên
// ToShellPath trả về nguyên văn và SHParseDisplayName / SHGetFileInfo hiểu được (icon, menu, Properties).
// Win32FileSystem::Enumerate liệt kê các ổ đĩa, mỗi mục tên "C:"; đường dẫn của mục là "C:/" (ChildPath).
inline constexpr const char* kThisPcPath = "::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
inline Path ThisPcPath() { return Path(kThisPcPath); }
inline bool IsThisPc(const Path& p) { return p.Str() == kThisPcPath; }
// Đường dẫn của mục `name` trong thư mục `dir` (kể cả thư mục ảo This PC).
inline Path ChildPath(const Path& dir, std::string_view name) {
    if (IsThisPc(dir)) return Path(Utf8(name) + "/");
    return dir.Join(name);
}

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) noexcept : h_(h) {}
    ~UniqueHandle() { Reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h_(o.h_) { o.h_ = INVALID_HANDLE_VALUE; }
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) {
            Reset();
            h_ = o.h_;
            o.h_ = INVALID_HANDLE_VALUE;
        }
        return *this;
    }

    HANDLE Get() const noexcept { return h_; }
    bool Valid() const noexcept { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }
    void Reset() noexcept {
        if (Valid()) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

class FindHandle {
public:
    explicit FindHandle(HANDLE h) noexcept : h_(h) {}
    ~FindHandle() {
        if (h_ != INVALID_HANDLE_VALUE) FindClose(h_);
    }
    FindHandle(const FindHandle&) = delete;
    FindHandle& operator=(const FindHandle&) = delete;
    HANDLE Get() const noexcept { return h_; }

private:
    HANDLE h_;
};

// Khởi tạo COM STA cho luồng hiện tại trong phạm vi đối tượng (nếu luồng chưa khởi tạo).
class ComScope {
public:
    ComScope() noexcept;
    ~ComScope();
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    bool needUninit_ = false;
};

} // namespace win32
