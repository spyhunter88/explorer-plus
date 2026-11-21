#pragma once
// IIconProvider cho macOS: NSWorkspace (icon) + QLThumbnailGenerator (thumbnail). Xem docs/ARCHITECTURE.md §7, §11.
//
// LUỒNG: gọi từ luồng nền nào cũng được (NSWorkspace / NSImage / QuickLookThumbnailing an toàn đa luồng).
// Bitmap trả về: BGRA, premultiplied alpha, top-down, đúng sizePx × sizePx (ảnh được căn giữa, giữ tỉ lệ).
// macOS không có "overlay" của Shell: GetOverlayIndex luôn trả 0 (tag Finder do UI vẽ riêng).
#include "ports/IIconProvider.h"

class MacIconProvider final : public IIconProvider {
public:
    Result<Bitmap> GetClassIcon(uint32_t iconClass, const Path& samplePath, uint32_t sizePx) override;
    Result<Bitmap> GetIcon(const Path& path, uint32_t sizePx) override;
    Result<Bitmap> GetThumbnail(const Path& path, uint32_t sizePx, const CancellationToken& cancel) override;
    int            GetOverlayIndex(const Path& path) override;
    Result<Bitmap> GetOverlayImage(int overlayIndex, uint32_t sizePx) override;
};
