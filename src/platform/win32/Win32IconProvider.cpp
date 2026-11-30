#include "win32/Win32IconProvider.h"

#include "win32/Win32Util.h"
#include "model/FileEntry.h"

#include <commctrl.h>
#include <commoncontrols.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
using namespace win32;

namespace {

Unexpected<FsError> NotSupported(const Path& path, const char* why) {
    return MakeUnexpected(FsError{FsErrorCode::NotSupported, path, 0, why});
}

Unexpected<FsError> FromHResult(HRESULT hr, const Path& path) {
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) return MakeUnexpected(MakeError(HRESULT_CODE(hr), path));
    return MakeUnexpected(FsError{FsErrorCode::Unknown, path, hr, {}});
}

// Đọc HBITMAP thành BGRA 32-bit top-down (chưa xử lý alpha).
bool ReadBitmap(HBITMAP hbm, Bitmap& out) {
    BITMAP bm{};
    if (!GetObjectW(hbm, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) return false;
    const int width = bm.bmWidth;
    const int height = bm.bmHeight < 0 ? -bm.bmHeight : bm.bmHeight;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;   // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    out.width = static_cast<uint32_t>(width);
    out.height = static_cast<uint32_t>(height);
    out.stride = out.width * 4;
    out.pixels.assign(static_cast<size_t>(out.stride) * out.height, 0);

    HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, hbm, 0, static_cast<UINT>(height), out.pixels.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    return lines == height;
}

bool HasAnyAlpha(const Bitmap& b) {
    for (size_t i = 3; i < b.pixels.size(); i += 4)
        if (b.pixels[i] != 0) return true;
    return false;
}

void Premultiply(Bitmap& b) {
    for (size_t i = 0; i + 3 < b.pixels.size(); i += 4) {
        const uint32_t a = b.pixels[i + 3];
        for (size_t c = 0; c < 3; ++c) b.pixels[i + c] = static_cast<uint8_t>((b.pixels[i + c] * a + 127) / 255);
    }
}

// HICON → Bitmap premultiplied. Icon cũ không có kênh alpha: dùng mask để tạo alpha.
Result<Bitmap> IconToBitmap(HICON icon, const Path& path) {
    ICONINFO info{};
    if (!GetIconInfo(icon, &info)) return Fail(GetLastError(), path);
    struct Cleanup {
        ICONINFO& i;
        ~Cleanup() {
            if (i.hbmColor) DeleteObject(i.hbmColor);
            if (i.hbmMask) DeleteObject(i.hbmMask);
        }
    } cleanup{info};

    if (!info.hbmColor) return NotSupported(path, "Monochrome icon");

    Bitmap color;
    if (!ReadBitmap(info.hbmColor, color)) return NotSupported(path, "Couldn't read the icon");

    if (HasAnyAlpha(color)) {
        Premultiply(color);   // icon 32-bit dùng straight alpha
        return color;
    }

    Bitmap mask;
    if (info.hbmMask && ReadBitmap(info.hbmMask, mask) && mask.width == color.width &&
        mask.height >= color.height) {
        for (size_t i = 0; i + 3 < color.pixels.size(); i += 4) {
            const bool transparent = mask.pixels[i] != 0;   // mask trắng = trong suốt
            color.pixels[i + 3] = transparent ? 0 : 255;
            if (transparent) color.pixels[i] = color.pixels[i + 1] = color.pixels[i + 2] = 0;
        }
    } else {
        for (size_t i = 3; i < color.pixels.size(); i += 4) color.pixels[i] = 255;
    }
    return color;
}

int ImageListFor(uint32_t sizePx) {
    if (sizePx <= 16) return SHIL_SMALL;
    if (sizePx <= 32) return SHIL_LARGE;
    if (sizePx <= 48) return SHIL_EXTRALARGE;
    return SHIL_JUMBO;
}

Result<Bitmap> IconFromList(int listId, int index, const Path& path) {
    ComPtr<IImageList> list;
    HRESULT hr = SHGetImageList(listId, IID_PPV_ARGS(&list));
    if (FAILED(hr)) return FromHResult(hr, path);

    HICON icon = nullptr;
    hr = list->GetIcon(index, ILD_TRANSPARENT, &icon);
    if (FAILED(hr) || !icon) return FromHResult(hr, path);
    auto bitmap = IconToBitmap(icon, path);
    DestroyIcon(icon);
    return bitmap;
}

// Phần có nội dung (alpha > 0) có nằm gọn trong góc trên trái cỡ `limit` px không.
bool ContentFitsInCorner(const Bitmap& b, uint32_t limit) {
    for (uint32_t y = 0; y < b.height; ++y)
        for (uint32_t x = 0; x < b.width; ++x)
            if (b.pixels[(static_cast<size_t>(y) * b.stride) + x * 4 + 3] != 0 && (x >= limit || y >= limit)) return false;
    return true;
}

Result<Bitmap> SystemIcon(int index, uint32_t sizePx, const Path& path) {
    const int listId = ImageListFor(sizePx);
    auto bitmap = IconFromList(listId, index, path);
    // Loại file không có icon 256px: list "jumbo" vẽ icon 48px ở góc trên trái của khung 256px
    // → thu nhỏ sẽ thành một chấm. Khi đó dùng bản 48px.
    if (listId == SHIL_JUMBO && bitmap && bitmap->width >= 128 && ContentFitsInCorner(*bitmap, 64))
        if (auto smaller = IconFromList(SHIL_EXTRALARGE, index, path)) return smaller;
    return bitmap;
}

} // namespace

Result<Bitmap> Win32IconProvider::GetClassIcon(uint32_t iconClass, const Path& samplePath, uint32_t sizePx) {
    ComScope com;
    // SHGFI_USEFILEATTRIBUTES: chỉ dựa vào tên/phần mở rộng, không chạm tới file (nhanh, an toàn với ổ mạng).
    const bool folder = iconClass == kIconClassFolder;
    const DWORD attributes = folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    // Icon thư mục chung không phụ thuộc đường dẫn mẫu (đường dẫn rỗng hay ổ đĩa sẽ cho icon khác).
    const std::wstring sample = folder ? std::wstring(L"Folder") : ToShellPath(samplePath);
    SHFILEINFOW info{};
    if (!SHGetFileInfoW(sample.c_str(), attributes, &info, sizeof(info),
                        SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES))
        return NotSupported(samplePath, "Couldn't get the icon for the file type");
    return SystemIcon(info.iIcon, sizePx, samplePath);
}

Result<Bitmap> Win32IconProvider::GetIcon(const Path& path, uint32_t sizePx) {
    ComScope com;
    SHFILEINFOW info{};
    // Vị trí ảo (This PC, "::{CLSID}" của mục trong khung điều hướng như điện thoại qua Phone Link): SHGetFileInfo
    // chỉ nhận qua PIDL; icon là icon Explorer hiện (DefaultIcon của CLSID), không phải icon thư mục đích.
    if (IsThisPc(path) || path.Str().rfind("::{", 0) == 0) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(ToShellPath(path).c_str(), nullptr, &pidl, 0, nullptr)) || !pidl)
            return NotSupported(path, "Couldn't get the icon");
        const DWORD_PTR ok = SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &info, sizeof(info),
                                            SHGFI_PIDL | SHGFI_SYSICONINDEX);
        CoTaskMemFree(pidl);
        if (!ok) return NotSupported(path, "Couldn't get the icon");
        return SystemIcon(info.iIcon, sizePx, path);
    }
    if (!SHGetFileInfoW(ToShellPath(path).c_str(), 0, &info, sizeof(info), SHGFI_SYSICONINDEX))
        return NotSupported(path, "Couldn't get the file's icon");
    return SystemIcon(info.iIcon, sizePx, path);
}

int Win32IconProvider::GetOverlayIndex(const Path& path) {
    ComScope com;
    // SHGFI_OVERLAYINDEX phải đi kèm SHGFI_ICON; overlay index nằm ở 8 bit cao của iIcon.
    SHFILEINFOW info{};
    if (!SHGetFileInfoW(ToShellPath(path).c_str(), 0, &info, sizeof(info),
                        SHGFI_ICON | SHGFI_SMALLICON | SHGFI_OVERLAYINDEX))
        return 0;
    if (info.hIcon) DestroyIcon(info.hIcon);
    return (info.iIcon >> 24) & 0xFF;
}

Result<Bitmap> Win32IconProvider::GetOverlayImage(int overlayIndex, uint32_t sizePx) {
    ComScope com;
    const Path none;
    if (overlayIndex <= 0) return NotSupported(none, "No overlay");
    ComPtr<IImageList> list;
    HRESULT hr = SHGetImageList(ImageListFor(sizePx), IID_PPV_ARGS(&list));
    if (FAILED(hr)) return FromHResult(hr, none);
    int image = -1;
    hr = list->GetOverlayImage(overlayIndex, &image);
    if (FAILED(hr) || image < 0) return NotSupported(none, "No overlay image");
    return SystemIcon(image, sizePx, none);
}

Result<Bitmap> Win32IconProvider::GetThumbnail(const Path& path, uint32_t sizePx, const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, path);
    ComScope com;

    ComPtr<IShellItemImageFactory> factory;
    HRESULT hr = SHCreateItemFromParsingName(ToShellPath(path).c_str(), nullptr, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return FromHResult(hr, path);

    HBITMAP hbm = nullptr;
    const SIZE size{static_cast<LONG>(sizePx), static_cast<LONG>(sizePx)};
    // File placeholder (cloud, điện thoại qua Phone Link): trình trích thumbnail phải đọc file → tải cả file về.
    // Chỉ lấy thumbnail đã có trong cache của Windows (provider thường đã đặt sẵn).
    SIIGBF flags = SIIGBF_THUMBNAILONLY;
    const DWORD attributes = GetFileAttributesW(ToNativePath(path).c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (FlagsFromAttributes(attributes, 1) & EntryFlag_Offline))
        flags |= SIIGBF_INCACHEONLY;
    hr = factory->GetImage(size, flags, &hbm);
    if (FAILED(hr) || !hbm) return NotSupported(path, "No thumbnail");
    if (cancel.IsCancelled()) {
        DeleteObject(hbm);
        return MakeFsError(FsErrorCode::Cancelled, path);
    }

    Bitmap out;
    const bool read = ReadBitmap(hbm, out);
    DeleteObject(hbm);
    if (!read) return NotSupported(path, "Couldn't read the thumbnail");
    // Thumbnail thường là ảnh đục; nếu kênh alpha trống thì coi như đục hoàn toàn.
    if (!HasAnyAlpha(out))
        for (size_t i = 3; i < out.pixels.size(); i += 4) out.pixels[i] = 255;
    return out;
}
