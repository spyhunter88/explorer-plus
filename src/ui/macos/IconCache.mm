#import "IconCache.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <string>
#include <unordered_map>
#include <unordered_set>

#include "AppModel.h"
#include "Format.h"
#include "macos/MacUtil.h"

NSNotificationName const kEPIconsChangedNotification = @"EPIconsChangedNotification";
NSNotificationName const kEPTagsChangedNotification = @"EPTagsChangedNotification";

namespace {

NSImage* ImageFromBitmap(const Bitmap& bmp, CGFloat points) {
    if (bmp.width == 0 || bmp.height == 0 || bmp.pixels.empty()) return nil;
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, bmp.pixels.data(), static_cast<CFIndex>(bmp.pixels.size()));
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CFRelease(data);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef image = CGImageCreate(bmp.width, bmp.height, 8, 32, bmp.stride, space,
                                     kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, provider, nullptr,
                                     true, kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    if (!image) return nil;
    NSImage* out = [[NSImage alloc] initWithCGImage:image size:NSMakeSize(points, points)];
    CGImageRelease(image);
    return out;
}

CGFloat ScreenScale() {
    const CGFloat s = NSScreen.mainScreen.backingScaleFactor;
    return s > 0 ? s : 2.0;
}

} // namespace

@implementation EPIconCache {
    NSMutableDictionary<NSString*, NSImage*>* _classIcons;
    NSCache<NSString*, NSImage*>* _pathIcons;
    NSCache<NSString*, id>* _thumbs;   // NSImage hoặc NSNull (không có thumbnail)
    NSMutableSet<NSString*>* _pending;
    NSOperationQueue* _iconQueue;
    NSOperationQueue* _thumbQueue;
    dispatch_queue_t _tagQueue;
    std::unordered_map<std::string, std::vector<macos::FinderTag>> _tags;
    std::unordered_set<std::string> _tagPending;
    BOOL _iconsNotifyPending;
    BOOL _tagsNotifyPending;
    NSImage* _folder;
    NSImage* _document;
}

+ (instancetype)shared {
    static EPIconCache* cache = [[EPIconCache alloc] init];
    return cache;
}

- (instancetype)init {
    if ((self = [super init])) {
        _classIcons = [NSMutableDictionary dictionary];
        _pathIcons = [[NSCache alloc] init];
        _pathIcons.countLimit = 3000;
        _thumbs = [[NSCache alloc] init];
        _thumbs.countLimit = 1500;
        _pending = [NSMutableSet set];
        _iconQueue = [[NSOperationQueue alloc] init];
        _iconQueue.maxConcurrentOperationCount = 2;
        _iconQueue.qualityOfService = NSQualityOfServiceUserInitiated;
        _thumbQueue = [[NSOperationQueue alloc] init];
        _thumbQueue.maxConcurrentOperationCount = 3;
        _thumbQueue.qualityOfService = NSQualityOfServiceUtility;
        _tagQueue = dispatch_queue_create("ExplorerPlus.Tags", DISPATCH_QUEUE_SERIAL);
        _folder = [[NSWorkspace sharedWorkspace] iconForContentType:UTTypeFolder];
        _document = [[NSWorkspace sharedWorkspace] iconForContentType:UTTypeData];
    }
    return self;
}

- (void)notifyIcons {
    if (_iconsNotifyPending) return;
    _iconsNotifyPending = YES;
    // Gộp các icon về trong ~50 ms thành một lần vẽ lại.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        self->_iconsNotifyPending = NO;
        [[NSNotificationCenter defaultCenter] postNotificationName:kEPIconsChangedNotification object:nil];
    });
}

- (void)notifyTags {
    if (_tagsNotifyPending) return;
    _tagsNotifyPending = YES;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        self->_tagsNotifyPending = NO;
        [[NSNotificationCenter defaultCenter] postNotificationName:kEPTagsChangedNotification object:nil];
    });
}

- (NSImage*)placeholder:(BOOL)directory size:(CGFloat)points {
    NSImage* base = directory ? _folder : _document;
    NSImage* copy = [base copy];
    copy.size = NSMakeSize(points, points);
    return copy;
}

- (NSImage*)iconForEntry:(const FileEntry&)entry path:(const Path&)path size:(CGFloat)points {
    if (entry.iconClass == macos::kIconClassOwn)
        return [self iconForPath:path directory:entry.IsDirectory() size:points];
    const uint32_t px = static_cast<uint32_t>(points * ScreenScale() + 0.5);
    NSString* key = [NSString stringWithFormat:@"c:%u:%u", entry.iconClass, px];
    if (NSImage* hit = _classIcons[key]) return hit;
    if (![_pending containsObject:key]) {
        [_pending addObject:key];
        const uint32_t cls = entry.iconClass;
        const BOOL directory = entry.IsDirectory();   // block bắt biến tham chiếu C++ theo tham chiếu: chép ra
        const Path sample = path;
        [_iconQueue addOperationWithBlock:^{
            auto r = AppModel::Get().icons.GetClassIcon(cls, sample, px);
            NSImage* image = r ? ImageFromBitmap(*r, points) : nil;
            dispatch_async(dispatch_get_main_queue(), ^{
                [self->_pending removeObject:key];
                self->_classIcons[key] = image ? image : [self placeholder:directory size:points];
                [self notifyIcons];
            });
        }];
    }
    return [self placeholder:entry.IsDirectory() size:points];
}

- (NSImage*)iconForPath:(const Path&)path directory:(BOOL)directory size:(CGFloat)points {
    const uint32_t px = static_cast<uint32_t>(points * ScreenScale() + 0.5);
    NSString* key = [NSString stringWithFormat:@"p:%u:%@", px, NS(path.Str())];
    if (NSImage* hit = [_pathIcons objectForKey:key]) return hit;
    if (![_pending containsObject:key]) {
        [_pending addObject:key];
        const Path p = path;
        [_iconQueue addOperationWithBlock:^{
            auto r = AppModel::Get().icons.GetIcon(p, px);
            NSImage* image = r ? ImageFromBitmap(*r, points) : nil;
            dispatch_async(dispatch_get_main_queue(), ^{
                [self->_pending removeObject:key];
                [self->_pathIcons setObject:image ? image : [self placeholder:directory size:points] forKey:key];
                [self notifyIcons];
            });
        }];
    }
    return [self placeholder:directory size:points];
}

+ (BOOL)wantsThumbnail:(std::string_view)name {
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0) return NO;
    std::string ext(name.substr(dot + 1));
    for (char& c : ext) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    static const std::unordered_set<std::string> kExt = {
        "jpg", "jpeg", "png", "gif", "heic", "heif", "tif", "tiff", "bmp", "webp", "avif", "psd", "svg", "ico",
        "icns", "raw", "cr2", "cr3", "nef", "arw", "dng", "orf", "raf", "rw2", "mov", "mp4", "m4v", "avi", "mkv",
        "hevc", "pdf", "key", "pages", "numbers", "docx", "xlsx", "pptx", "usdz", "rtf"};
    return kExt.count(ext) ? YES : NO;
}

- (NSImage*)thumbnailForPath:(const Path&)path size:(CGFloat)points {
    const uint32_t px = static_cast<uint32_t>(points * ScreenScale() + 0.5);
    NSString* key = [NSString stringWithFormat:@"t:%u:%@", px, NS(path.Str())];
    id hit = [_thumbs objectForKey:key];
    if ([hit isKindOfClass:[NSImage class]]) return hit;
    if (hit) return nil;   // NSNull: không có thumbnail
    // Hàng đợi quá dài (vừa cuộn qua cả nghìn ảnh): bỏ bớt, hàng nào còn hiện sẽ được yêu cầu lại.
    if (![_pending containsObject:key] && _thumbQueue.operationCount < 200) {
        [_pending addObject:key];
        const Path p = path;
        [_thumbQueue addOperationWithBlock:^{
            auto r = AppModel::Get().icons.GetThumbnail(p, px, CancellationToken{});
            NSImage* image = r ? ImageFromBitmap(*r, points) : nil;
            dispatch_async(dispatch_get_main_queue(), ^{
                [self->_pending removeObject:key];
                [self->_thumbs setObject:image ? (id)image : (id)[NSNull null] forKey:key];
                if (image) [self notifyIcons];
            });
        }];
    }
    return nil;
}

- (void)forgetPath:(const Path&)path {
    NSString* p = NS(path.Str());
    for (NSNumber* px in @[ @32, @64, @128, @256, @512 ]) {
        [_thumbs removeObjectForKey:[NSString stringWithFormat:@"t:%@:%@", px, p]];
        [_pathIcons removeObjectForKey:[NSString stringWithFormat:@"p:%@:%@", px, p]];
    }
}

- (const std::vector<macos::FinderTag>*)tagsForPath:(const Path&)path {
    if (path.Empty() || macos::IsVirtual(path)) return nullptr;
    auto it = _tags.find(path.Str());
    if (it != _tags.end()) return &it->second;
    if (_tagPending.insert(path.Str()).second) {
        const Path p = path;
        dispatch_async(_tagQueue, ^{
            std::vector<macos::FinderTag> tags = macos::ReadTags(p);
            dispatch_async(dispatch_get_main_queue(), ^{
                self->_tagPending.erase(p.Str());
                if (self->_tags.size() > 20000) self->_tags.clear();
                const bool any = !tags.empty();
                for (const auto& t : tags) AppModel::Get().RememberTag(t);   // tag mới thấy → hiện ở sidebar
                self->_tags[p.Str()] = tags;
                if (any) [self notifyTags];
            });
        });
    }
    return nullptr;
}

- (void)forgetTagsUnder:(const Path&)dir {
    const Utf8 prefix = dir.Str() == "/" ? Utf8("/") : dir.Str() + "/";
    for (auto it = _tags.begin(); it != _tags.end();) {
        const std::string& p = it->first;
        const bool direct = p.compare(0, prefix.size(), prefix) == 0 && p.find('/', prefix.size()) == std::string::npos;
        it = direct ? _tags.erase(it) : std::next(it);
    }
}

- (void)setTags:(const std::vector<macos::FinderTag>&)tags forPath:(const Path&)path {
    _tags[path.Str()] = tags;
    [self notifyTags];
}

@end

NSColor* EPTagColor(int c) {
    switch (c) {
    case 1: return NSColor.systemGrayColor;
    case 2: return NSColor.systemGreenColor;
    case 3: return NSColor.systemPurpleColor;
    case 4: return NSColor.systemBlueColor;
    case 5: return NSColor.systemYellowColor;
    case 6: return NSColor.systemRedColor;
    case 7: return NSColor.systemOrangeColor;
    default: return NSColor.tertiaryLabelColor;
    }
}
