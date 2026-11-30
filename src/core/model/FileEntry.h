#pragma once
// Mô hình dữ liệu thư mục. Xem docs/ARCHITECTURE.md §6 (QĐ-4).
//
// - FileEntry KHÔNG giữ handle OS (PIDL, NSURL...). Platform tạo handle khi cần từ Path.
// - Tên và sort key nằm trong arena của DirectorySnapshot: 1 lần cấp phát cho cả thư mục.
// - DirectorySnapshot bất biến sau khi tạo; chia sẻ giữa các luồng qua shared_ptr<const>.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "model/FsError.h"
#include "model/Path.h"

enum EntryFlags : uint16_t {
    EntryFlag_None      = 0,
    EntryFlag_Directory = 1 << 0,
    EntryFlag_Hidden    = 1 << 1,
    EntryFlag_System    = 1 << 2,
    EntryFlag_Symlink   = 1 << 3,
    EntryFlag_ReadOnly  = 1 << 4,
    EntryFlag_Package   = 1 << 5,   // macOS bundle (.app...) — hiển thị như file
    // File placeholder của cloud / điện thoại (OneDrive, Phone Link...): nội dung chưa có trên máy, đọc nội dung
    // sẽ tải cả file về. Thumbnail, xem trước, tìm theo nội dung không được tự đọc những file này.
    EntryFlag_Offline   = 1 << 6,
};

struct FileEntry {
    uint32_t nameOffset    = 0;   // vào DirectorySnapshot::nameArena
    uint32_t sortKeyOffset = 0;   // vào DirectorySnapshot::sortKeyArena
    uint16_t nameLength    = 0;
    uint16_t sortKeyLength = 0;
    uint16_t flags         = EntryFlag_None;
    uint16_t reserved      = 0;
    uint32_t iconClass     = 0;   // id nhóm icon dùng chung (theo phần mở rộng); 0 = cần icon riêng
    uint64_t size          = 0;
    int64_t  modifiedTime  = 0;   // Unix time, đơn vị 100ns

    bool IsDirectory() const noexcept { return (flags & EntryFlag_Directory) != 0; }
    bool IsHidden() const noexcept { return (flags & EntryFlag_Hidden) != 0; }
};

struct DirectorySnapshot {
    Path                   path;
    std::vector<FileEntry> entries;
    std::string            nameArena;      // tên UTF-8 nối liền
    std::string            sortKeyArena;   // khoá so sánh do platform tính (memcmp được)
    uint64_t               generation = 0;
    std::optional<FsError> partialError;   // một số mục không đọc được, snapshot vẫn dùng được

    std::string_view Name(const FileEntry& e) const noexcept {
        return std::string_view(nameArena).substr(e.nameOffset, e.nameLength);
    }
    std::string_view SortKey(const FileEntry& e) const noexcept {
        return std::string_view(sortKeyArena).substr(e.sortKeyOffset, e.sortKeyLength);
    }
};

// Thông tin chi tiết một file (Stat), không dùng cho liệt kê hàng loạt.
struct FileEntryDetails {
    Path     path;
    uint16_t flags        = EntryFlag_None;
    uint64_t size         = 0;
    int64_t  createdTime  = 0;
    int64_t  modifiedTime = 0;
};
