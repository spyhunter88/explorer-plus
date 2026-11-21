#include "macos/MacIconProvider.h"

#import <AppKit/AppKit.h>
#import <QuickLookThumbnailing/QuickLookThumbnailing.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <algorithm>
#include <chrono>

#include "macos/MacUtil.h"

namespace {

// Vẽ CGImage vào bitmap BGRA premultiplied sizePx × sizePx, căn giữa, giữ tỉ lệ.
Result<Bitmap> Rasterize(CGImageRef image, uint32_t sizePx, const Path& path) {
    if (!image || sizePx == 0) return MakeFsError(FsErrorCode::NotSupported, path);
    Bitmap bmp;
    bmp.width = bmp.height = sizePx;
    bmp.stride = sizePx * 4;
    bmp.pixels.assign(static_cast<size_t>(bmp.stride) * sizePx, 0);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    // Little-endian + alpha đầu (ARGB theo số nguyên 32 bit) = byte B, G, R, A trong bộ nhớ.
    CGContextRef ctx = CGBitmapContextCreate(bmp.pixels.data(), sizePx, sizePx, 8, bmp.stride, space,
                                             kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(space);
    if (!ctx) return MakeFsError(FsErrorCode::Unknown, path);
    const double w = static_cast<double>(CGImageGetWidth(image));
    const double h = static_cast<double>(CGImageGetHeight(image));
    const double scale = std::min(sizePx / std::max(w, 1.0), sizePx / std::max(h, 1.0));
    const double dw = w * scale, dh = h * scale;
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    // CGBitmapContext có gốc toạ độ ở góc DƯỚI: vẽ bình thường thì hàng đầu của bộ nhớ là hàng trên cùng.
    CGContextDrawImage(ctx, CGRectMake((sizePx - dw) / 2, (sizePx - dh) / 2, dw, dh), image);
    CGContextRelease(ctx);
    return bmp;
}

Result<Bitmap> RasterizeNSImage(NSImage* image, uint32_t sizePx, const Path& path) {
    if (!image) return MakeFsError(FsErrorCode::NotSupported, path);
    // Rect tính bằng pixel: NSImage chọn representation gần cỡ này nhất (icon 16/32/128/256/512/1024).
    NSRect rect = NSMakeRect(0, 0, sizePx, sizePx);
    NSDictionary* hints = @{NSImageHintInterpolation : @(NSImageInterpolationHigh)};
    CGImageRef cg = [image CGImageForProposedRect:&rect context:nil hints:hints];
    return Rasterize(cg, sizePx, path);
}

NSString* ToNS(const Path& p) { return [NSString stringWithUTF8String:p.Str().c_str()]; }

} // namespace

Result<Bitmap> MacIconProvider::GetClassIcon(uint32_t iconClass, const Path& samplePath, uint32_t sizePx) {
    @autoreleasepool {
        UTType* type = nil;
        if (iconClass == macos::kIconClassFolder) {
            type = UTTypeFolder;
        } else if (iconClass == macos::kIconClassNoExtension) {
            type = UTTypeData;
        } else {
            const std::string_view name = samplePath.FileName();
            const size_t dot = name.rfind('.');
            if (dot != std::string_view::npos && dot > 0) {
                NSString* ext = [[NSString alloc] initWithBytes:name.data() + dot + 1
                                                         length:name.size() - dot - 1
                                                       encoding:NSUTF8StringEncoding];
                if (ext) type = [UTType typeWithFilenameExtension:ext];
            }
            if (!type) type = UTTypeData;
        }
        NSImage* image = [[NSWorkspace sharedWorkspace] iconForContentType:type];
        return RasterizeNSImage(image, sizePx, samplePath);
    }
}

Result<Bitmap> MacIconProvider::GetIcon(const Path& path, uint32_t sizePx) {
    @autoreleasepool {
        if (macos::IsVirtual(path)) {   // "Máy tính": icon máy Mac
            NSImage* image = [NSImage imageNamed:NSImageNameComputer];
            return RasterizeNSImage(image, sizePx, path);
        }
        NSString* p = ToNS(path);
        if (!p) return MakeFsError(FsErrorCode::InvalidName, path);
        NSImage* image = [[NSWorkspace sharedWorkspace] iconForFile:p];
        return RasterizeNSImage(image, sizePx, path);
    }
}

Result<Bitmap> MacIconProvider::GetThumbnail(const Path& path, uint32_t sizePx, const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, path);
    if (macos::IsVirtual(path)) return MakeFsError(FsErrorCode::NotSupported, path);
    @autoreleasepool {
        NSURL* url = [NSURL fileURLWithFileSystemRepresentation:path.Str().c_str() isDirectory:NO relativeToURL:nil];
        if (!url) return MakeFsError(FsErrorCode::InvalidName, path);
        // Cỡ tính bằng point với scale 1 → đúng sizePx pixel. Chỉ lấy thumbnail thật (không lấy icon dự phòng).
        QLThumbnailGenerationRequest* request = [[QLThumbnailGenerationRequest alloc]
              initWithFileAtURL:url
                           size:CGSizeMake(sizePx, sizePx)
                          scale:1.0
            representationTypes:QLThumbnailGenerationRequestRepresentationTypeThumbnail];
        __block CGImageRef result = nullptr;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        QLThumbnailGenerator* generator = [QLThumbnailGenerator sharedGenerator];
        [generator generateBestRepresentationForRequest:request
                                      completionHandler:^(QLThumbnailRepresentation* rep, NSError*) {
                                          if (rep.CGImage) result = CGImageRetain(rep.CGImage);
                                          dispatch_semaphore_signal(done);
                                      }];
        // Chờ theo từng nhịp ngắn để còn kiểm tra huỷ; tối đa ~10 giây (file trên ổ mạng chậm).
        bool finished = false;
        for (int i = 0; i < 200 && !finished; ++i) {
            finished = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC)) == 0;
            if (!finished && cancel.IsCancelled()) break;
        }
        if (!finished) {
            [generator cancelRequest:request];
            // completionHandler vẫn sẽ chạy (với lỗi huỷ); chờ để không ghi vào `result` sau khi hàm trả về.
            dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
            if (result) CGImageRelease(result);
            return MakeFsError(cancel.IsCancelled() ? FsErrorCode::Cancelled : FsErrorCode::Unknown, path);
        }
        if (!result) return MakeFsError(FsErrorCode::NotSupported, path);
        Result<Bitmap> bmp = Rasterize(result, sizePx, path);
        CGImageRelease(result);
        return bmp;
    }
}

int MacIconProvider::GetOverlayIndex(const Path&) { return 0; }

Result<Bitmap> MacIconProvider::GetOverlayImage(int, uint32_t) {
    return MakeFsError(FsErrorCode::NotSupported);
}
