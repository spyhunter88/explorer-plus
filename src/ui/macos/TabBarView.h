#pragma once
// Thanh tab của MỘT panel (tự vẽ): [tab][tab][+] ........ [▾ N]
// Bấm chọn, × đóng, chuột giữa đóng, chuột phải menu, nháy đúp chỗ trống mở tab mới.
// Kéo tab: đổi chỗ, sang panel kia, sang cửa sổ khác (thả lên thanh tab của nó), thả ra ngoài → cửa sổ mới.
// Thả file lên một tab → copy / di chuyển vào thư mục của tab đó.
#import <AppKit/AppKit.h>

#include <cstdint>

extern NSPasteboardType const EPTabPasteboardType;   // nội dung: chuỗi do delegate tạo (dragTokenForTab)

@interface EPTabItem : NSObject
@property(nonatomic) uint64_t tabId;
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* toolTip;
@property(nonatomic, strong) NSImage* icon;
@property(nonatomic) BOOL active;
@property(nonatomic) BOOL loading;
@end

@class EPTabBarView;

@protocol EPTabBarDelegate <NSObject>
- (void)tabBar:(EPTabBarView*)bar selectTab:(uint64_t)tabId;
- (void)tabBar:(EPTabBarView*)bar closeTab:(uint64_t)tabId;
- (void)tabBarNewTab:(EPTabBarView*)bar;
- (NSMenu*)tabBar:(EPTabBarView*)bar menuForTab:(uint64_t)tabId;
- (NSMenu*)tabBarListMenu:(EPTabBarView*)bar;
- (NSString*)tabBar:(EPTabBarView*)bar dragTokenForTab:(uint64_t)tabId;
- (BOOL)tabBar:(EPTabBarView*)bar acceptTabToken:(NSString*)token atSlot:(NSUInteger)slot;
- (void)tabBar:(EPTabBarView*)bar tabDraggedOut:(uint64_t)tabId toScreenPoint:(NSPoint)point;
- (NSDragOperation)tabBar:(EPTabBarView*)bar validateFiles:(id<NSDraggingInfo>)info onTab:(uint64_t)tabId;
- (BOOL)tabBar:(EPTabBarView*)bar acceptFiles:(id<NSDraggingInfo>)info onTab:(uint64_t)tabId;
@end

@interface EPTabBarView : NSView <NSDraggingSource>
@property(nonatomic, weak) id<EPTabBarDelegate> delegate;
@property(nonatomic, copy) NSArray<EPTabItem*>* items;
@property(nonatomic) BOOL paneActive;   // panel đang hoạt động: tab đang mở có vạch màu nhấn
@end
