#pragma once
// IEnvironment cho macOS. Xem docs/ARCHITECTURE.md §12.
#include <vector>

#include "ports/IEnvironment.h"

class MacEnvironment final : public IEnvironment {
public:
    // $EXPLORERPLUS_DATA_DIR nếu có, ngược lại ~/Library/Application Support/ExplorerPlus.
    Path UserDataDirectory() const override;
    Path HomeDirectory() const override;
    // Home, Desktop, Documents, Downloads, Applications, Pictures, Music, Movies, iCloud Drive (nếu có) —
    // tên theo ngôn ngữ hệ thống (NSFileManager displayNameAtPath).
    std::vector<KnownPlace> KnownPlaces() const override;
    // Các volume đang gắn và hiện trong Finder ("/" trước). usb = tháo được (ejectable / removable) và
    // không phải ổ trong.
    std::vector<DriveInfo> Drives() const override;
    // File / thư mục mở gần đây (Spotlight: kMDItemLastUsedDate trong 30 ngày), mới nhất trước.
    std::vector<KnownPlace> RecentItems(size_t maxCount) const override;
};

namespace macos {
// Dùng chung cho MacEnvironment::Drives và thư mục ảo "mac:computer". Có thể chậm (ổ mạng).
std::vector<DriveInfo> MountedVolumes();
} // namespace macos
