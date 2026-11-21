#pragma once
// Vòng đời ứng dụng macOS: menu chính, Dock menu (tương đương jump list của taskbar Windows), mở thư mục từ
// Finder / Dock / Services ("Open in ExplorerPlus"), khôi phục phiên, badge số thao tác đang chạy trên Dock.
// Một tiến trình, nhiều cửa sổ (LaunchServices bảo đảm chỉ một instance).
#import <AppKit/AppKit.h>

@interface EPAppDelegate : NSObject <NSApplicationDelegate, NSMenuItemValidation>
- (void)updateDockBadge;
@end
