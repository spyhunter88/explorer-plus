#pragma once
// Port lấy icon/thumbnail dạng bitmap CPU. UI tự upload lên GPU và cache.
// Xem docs/ARCHITECTURE.md §7, §11.
//
// LUỒNG: chỉ gọi từ thumbnail worker. Trên Windows, worker đó phải là luồng COM STA.

#include <cstdint>

#include "model/Bitmap.h"
#include "model/FsError.h"
#include "model/Path.h"
#include "util/CancellationToken.h"

class IIconProvider {
public:
    virtual ~IIconProvider() = default;

    // Icon dùng chung cho một iconClass (theo phần mở rộng). `samplePath` là một file thuộc nhóm đó.
    virtual Result<Bitmap> GetClassIcon(uint32_t iconClass, const Path& samplePath, uint32_t sizePx) = 0;

    // Icon riêng của một file (.exe, .app, thư mục đặc biệt...).
    virtual Result<Bitmap> GetIcon(const Path& path, uint32_t sizePx) = 0;

    virtual Result<Bitmap> GetThumbnail(const Path& path, uint32_t sizePx, const CancellationToken& cancel) = 0;

    // Overlay của Shell (trạng thái đồng bộ Dropbox/OneDrive, shortcut, chia sẻ...).
    // 0 = không có overlay. Gọi các shell extension của hãng thứ ba → có thể chậm, chỉ gọi từ luồng nền.
    virtual int GetOverlayIndex(const Path& path) = 0;
    // Ảnh overlay (vẽ đè lên icon cùng cỡ), dùng chung cho mọi file có cùng overlay index.
    virtual Result<Bitmap> GetOverlayImage(int overlayIndex, uint32_t sizePx) = 0;
};
