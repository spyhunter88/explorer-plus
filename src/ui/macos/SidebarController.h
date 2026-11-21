#pragma once
// Sidebar (NSOutlineView kiểu source list). Các mục lớn, bấm tiêu đề để thu gọn (lưu trong phiên):
//   Favorites   — IEnvironment::KnownPlaces (Home, Desktop, Documents, Downloads, Applications...)
//   Pinned      — thư mục người dùng ghim (settings.txt, dùng chung mọi cửa sổ); thả thư mục vào để ghim
//   Workspaces  — bộ tab đã lưu (khi bật trong Cài đặt)
//   Recent      — file / thư mục mở gần đây (Spotlight), lọc theo Cài đặt
//   Computer    — các volume (cây thư mục mở rộng được), nút ⏏ cho ổ tháo được
//   Tags        — (chỉ macOS) tag Finder: bấm để xem mọi file mang tag (Spotlight); thả file vào để gắn tag
#import <AppKit/AppKit.h>

#include "model/Path.h"

@class EPWindowController;

@interface EPSidebarController : NSViewController
- (instancetype)initWithOwner:(EPWindowController*)owner;
- (void)reload;                                // dữ liệu AppModel đổi
- (void)highlightPath:(const Path&)path;       // tô mục ứng với thư mục đang mở
@end
