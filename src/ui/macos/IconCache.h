#pragma once
// Cache icon / thumbnail / tag Finder cho mọi cửa sổ. Xem docs/ARCHITECTURE.md §11 ("Icon: cache 2 tầng").
//
// - Icon theo iconClass (dùng chung theo đuôi file) hoặc theo đường dẫn (iconClass == kIconClassOwn: .app,
//   thư mục đặc biệt, volume, alias), thumbnail theo đường dẫn. Mỗi loại theo cỡ (point) × scale màn hình.
// - Chưa có trong cache: trả về icon tạm (folder / document chung) và nạp trên luồng nền qua IIconProvider;
//   xong thì gửi kEPIconsChangedNotification (gộp) để các danh sách vẽ lại hàng đang hiện.
// - Tag Finder: đọc xattr trên luồng nền cho đúng các mục đang hiện; kEPTagsChangedNotification khi có.
// Chỉ gọi trên main thread.
#import <AppKit/AppKit.h>

#include <vector>

#include "macos/MacTags.h"
#include "model/FileEntry.h"
#include "model/Path.h"

extern NSNotificationName const kEPIconsChangedNotification;
extern NSNotificationName const kEPTagsChangedNotification;

@interface EPIconCache : NSObject
+ (instancetype)shared;
- (NSImage*)iconForEntry:(const FileEntry&)entry path:(const Path&)path size:(CGFloat)points;
- (NSImage*)iconForPath:(const Path&)path directory:(BOOL)directory size:(CGFloat)points;
// nil nếu chưa có / không có thumbnail (đã yêu cầu nạp).
- (NSImage*)thumbnailForPath:(const Path&)path size:(CGFloat)points;
// Ảnh, video, PDF... — loại có thumbnail đáng lấy.
+ (BOOL)wantsThumbnail:(std::string_view)name;
- (void)forgetPath:(const Path&)path;   // file đổi (thumbnail cũ)

// Tag: nullptr nếu chưa nạp (đã yêu cầu nạp); vector rỗng nếu không có tag.
- (const std::vector<macos::FinderTag>*)tagsForPath:(const Path&)path;
- (void)forgetTagsUnder:(const Path&)dir;   // thư mục vừa được liệt kê lại
- (void)setTags:(const std::vector<macos::FinderTag>&)tags forPath:(const Path&)path;   // sau khi ghi
@end

NSColor* EPTagColor(int finderColor);   // màu chấm tag theo mã màu Finder (0 = xám nhạt viền)
