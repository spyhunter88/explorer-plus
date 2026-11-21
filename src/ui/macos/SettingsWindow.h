#pragma once
// Cài đặt (⌘,). Như quy ước macOS, thay đổi áp dụng ngay (không có nút OK). Dữ liệu ở settings.txt /
// workspaces.txt / tags.txt (AppModel), dùng chung mọi cửa sổ. Các thẻ tương ứng hộp thoại Cài đặt của Windows:
// General, View, Recent, Workspaces, Dock Menu (= Taskbar), Context Menu (= Menu), và Tags (chỉ macOS).
#import <AppKit/AppKit.h>

typedef NS_ENUM(NSInteger, EPSettingsPage) {
    EPSettingsPageGeneral = 0,
    EPSettingsPageView,
    EPSettingsPageRecent,
    EPSettingsPageWorkspaces,
    EPSettingsPageDock,
    EPSettingsPageMenu,
    EPSettingsPageTags,
};

@interface EPSettingsWindow : NSWindowController
+ (void)showPage:(NSInteger)page;   // < 0: thẻ mở lần trước
@end
