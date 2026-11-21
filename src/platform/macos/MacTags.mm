#include "macos/MacTags.h"

#import <AppKit/AppKit.h>

#include <sys/xattr.h>

#include <cerrno>

#include "macos/MacUtil.h"

namespace macos {

namespace {

constexpr const char* kTagsXattr = "com.apple.metadata:_kMDItemUserTags";

} // namespace

std::vector<FinderTag> ReadTags(const Path& path) {
    std::vector<FinderTag> out;
    const char* p = path.Str().c_str();
    const ssize_t size = getxattr(p, kTagsXattr, nullptr, 0, 0, XATTR_NOFOLLOW);
    if (size <= 0 || size > (1 << 20)) return out;
    std::string buf(static_cast<size_t>(size), '\0');
    const ssize_t got = getxattr(p, kTagsXattr, buf.data(), buf.size(), 0, XATTR_NOFOLLOW);
    if (got <= 0) return out;
    @autoreleasepool {
        NSData* data = [NSData dataWithBytes:buf.data() length:static_cast<NSUInteger>(got)];
        id plist = [NSPropertyListSerialization propertyListWithData:data options:0 format:nil error:nil];
        if (![plist isKindOfClass:[NSArray class]]) return out;
        for (id item in (NSArray*)plist) {
            if (![item isKindOfClass:[NSString class]]) continue;
            NSString* s = item;
            FinderTag t;
            const NSRange nl = [s rangeOfString:@"\n" options:NSBackwardsSearch];
            if (nl.location != NSNotFound) {
                t.color = [[s substringFromIndex:nl.location + 1] intValue];
                s = [s substringToIndex:nl.location];
            }
            if (t.color < 0 || t.color > 7) t.color = 0;
            if (const char* c = s.UTF8String) t.name = c;
            if (!t.name.empty()) out.push_back(std::move(t));
        }
    }
    return out;
}

Result<void> WriteTags(const Path& path, const std::vector<FinderTag>& tags) {
    const char* p = path.Str().c_str();
    if (tags.empty()) {
        if (removexattr(p, kTagsXattr, XATTR_NOFOLLOW) != 0 && errno != ENOATTR) return FailErrno(errno, path);
        return {};
    }
    @autoreleasepool {
        NSMutableArray* array = [NSMutableArray array];
        for (const FinderTag& t : tags) {
            NSString* name = [NSString stringWithUTF8String:t.name.c_str()];
            if (!name) continue;
            [array addObject:t.color > 0 ? [NSString stringWithFormat:@"%@\n%d", name, t.color] : name];
        }
        NSData* data = [NSPropertyListSerialization dataWithPropertyList:array
                                                                  format:NSPropertyListBinaryFormat_v1_0
                                                                 options:0
                                                                   error:nil];
        if (!data) return MakeFsError(FsErrorCode::Unknown, path);
        if (setxattr(p, kTagsXattr, data.bytes, data.length, 0, XATTR_NOFOLLOW) != 0) return FailErrno(errno, path);
    }
    return {};
}

std::vector<FinderTag> StandardTags() {
    // Chỉ số trong -[NSWorkspace fileLabels] chính là mã màu của Finder.
    static constexpr int kSidebarOrder[] = {6, 7, 5, 2, 4, 3, 1};
    static const char* kEnglish[] = {"None", "Gray", "Green", "Purple", "Blue", "Yellow", "Red", "Orange"};
    std::vector<FinderTag> out;
    @autoreleasepool {
        NSArray<NSString*>* labels = [[NSWorkspace sharedWorkspace] fileLabels];
        for (int color : kSidebarOrder) {
            FinderTag t;
            t.color = color;
            if (labels.count > static_cast<NSUInteger>(color) && labels[color].UTF8String) t.name = labels[color].UTF8String;
            else t.name = kEnglish[color];
            out.push_back(std::move(t));
        }
    }
    return out;
}

} // namespace macos
