#pragma once
// Thông tin môi trường do platform cung cấp. Xem docs/ARCHITECTURE.md §12.

#include <cstdint>
#include <vector>

#include "model/Path.h"
#include "ports/IFileSystem.h"   // VolumeKind

// Thư mục quen thuộc cho mục "Truy cập nhanh" (Home, Desktop, Downloads...).
struct KnownPlace {
    Utf8 name;   // tên hiển thị theo ngôn ngữ hệ thống
    Path path;
    bool directory = true;
};

// Một ổ đĩa cho mục "Máy tính".
struct DriveInfo {
    Path       root;          // "C:/"
    Utf8       displayName;   // "Ổ đĩa cục bộ (C:)"
    VolumeKind kind = VolumeKind::Unknown;
    uint64_t   totalBytes = 0;
    uint64_t   freeBytes = 0;
    bool       ready = false;   // false: ổ CD trống, ổ mạng mất kết nối...
    // Gắn qua USB (USB flash, ổ cứng / SSD ngoài, đầu đọc thẻ USB) và không phải ổ hệ thống:
    // menu có Eject (gỡ thiết bị an toàn) và Format.
    bool       usb = false;
    // Ổ mạng: Drives() không hỏi dung lượng (server chết làm lời gọi chặn hàng chục giây). Phía gọi hỏi riêng bằng
    // DriveSpace trên luồng của vùng ổ đó rồi cập nhật ready / totalBytes / freeBytes.
    bool       spacePending = false;
};

// Vị trí ngoài các ổ có ký tự đang gắn (mục "This PC" của sidebar).
enum class LocationKind : uint8_t {
    Cloud,             // thư mục đồng bộ: OneDrive, Google Drive (Mirror), Dropbox, điện thoại qua Phone Link...
    NetworkDrive,      // ổ mạng đã nhớ nhưng chưa nối lại (Explorer hiện dấu X đỏ)
    NetworkShortcut,   // "Add a network location" trỏ tới share / WebDAV có đường dẫn
};
struct LocationInfo {
    LocationKind kind = LocationKind::Cloud;
    Path         path;          // thư mục; ổ mạng: "Z:/"
    Utf8         displayName;
    Utf8         provider;      // Cloud: "OneDrive", "CrossDevice" (Phone Link)...
    Utf8         remote;        // NetworkDrive: "\\server\share"
    bool         connected = true;
    // Cloud: mục cấp cao nhất của khung điều hướng (cùng cấp với This PC, như Explorer); thứ tự tăng dần theo
    // sortOrder, mục có sortOrder < kThisPcSortOrder đứng trên This PC.
    int          sortOrder = 0;
    static constexpr int kThisPcSortOrder = 0x50;
    // Đường dẫn ảo chỉ để lấy icon giống Explorer (Windows: "::{CLSID}"). Rỗng: icon của `path`.
    Path         iconPath;
};

class IEnvironment {
public:
    virtual ~IEnvironment() = default;

    // %APPDATA%\ExplorerPlus  |  ~/Library/Application Support/ExplorerPlus
    virtual Path UserDataDirectory() const = 0;
    virtual Path HomeDirectory() const = 0;

    // Hai hàm dưới có thể chậm (Shell, ổ mạng, ổ CD) — chỉ gọi từ luồng nền.
    virtual std::vector<KnownPlace> KnownPlaces() const = 0;
    virtual std::vector<DriveInfo>  Drives() const = 0;
    // File / thư mục mở gần đây của hệ thống (mới nhất trước), chỉ những mục còn tồn tại.
    virtual std::vector<KnownPlace> RecentItems(size_t maxCount) const = 0;
    // Thư mục đồng bộ cloud, ổ mạng chưa nối lại, network location. Không chạm ổ mạng. Gọi từ luồng nền.
    virtual std::vector<LocationInfo> Locations() const { return {}; }
    // Dung lượng ổ `root`. Ổ mạng: có thể chặn lâu — gọi trên luồng riêng của vùng ổ đó. false: không sẵn sàng.
    virtual bool DriveSpace(const Path& root, uint64_t& totalBytes, uint64_t& freeBytes) const {
        (void)root; (void)totalBytes; (void)freeBytes;
        return false;
    }
};
