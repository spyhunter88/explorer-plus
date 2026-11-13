#pragma once
// IIconProvider cho Windows (system image list + IShellItemImageFactory).
// Xem docs/ARCHITECTURE.md §7, §11.
//
// LUỒNG: gọi từ thumbnail worker. Mỗi lời gọi tự khởi tạo COM STA nếu luồng chưa khởi tạo,
// nhưng nên dùng một luồng STA cố định để tránh chi phí khởi tạo lặp lại.
// Bitmap trả về: BGRA, premultiplied alpha, top-down. Kích thước thật có thể khác sizePx
// (theo các cỡ của system image list: 16, 32, 48, 256) — UI tự co giãn.

#include "ports/IIconProvider.h"

class Win32IconProvider final : public IIconProvider {
public:
    Result<Bitmap> GetClassIcon(uint32_t iconClass, const Path& samplePath, uint32_t sizePx) override;
    Result<Bitmap> GetIcon(const Path& path, uint32_t sizePx) override;
    Result<Bitmap> GetThumbnail(const Path& path, uint32_t sizePx, const CancellationToken& cancel) override;
    int            GetOverlayIndex(const Path& path) override;
    Result<Bitmap> GetOverlayImage(int overlayIndex, uint32_t sizePx) override;
};
