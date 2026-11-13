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
};

class IEnvironment {
public:
    virtual ~IEnvironment() = default;

    // %APPDATA%\DualNativeFileManager  |  ~/Library/Application Support/DualNativeFileManager
    virtual Path UserDataDirectory() const = 0;
    virtual Path HomeDirectory() const = 0;

    // Hai hàm dưới có thể chậm (Shell, ổ mạng, ổ CD) — chỉ gọi từ luồng nền.
    virtual std::vector<KnownPlace> KnownPlaces() const = 0;
    virtual std::vector<DriveInfo>  Drives() const = 0;
    // File / thư mục mở gần đây của hệ thống (mới nhất trước), chỉ những mục còn tồn tại.
    virtual std::vector<KnownPlace> RecentItems(size_t maxCount) const = 0;
};
