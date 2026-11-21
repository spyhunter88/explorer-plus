#pragma once
// Một cửa sổ chính (tương đương MainWindow của Windows). Xem docs/ARCHITECTURE.md §11.3.
//
//   ┌ toolbar: [sidebar] [Mới] | [✂][⧉][📋][✎][🗑] | [Xem ▾][Đuôi][Ẩn][Xem trước] [◫][💾] ............ [🔍] ┐
//   ├──────────┬────────────────────────────────┬────────────────────────────┬─────────────┤
//   │ Sidebar  │ [tab][tab][+]           [▾ N]  │ (panel thứ hai — tuỳ chọn) │ Xem trước   │
//   │ Favorites│ [‹][›][↑] [ Macintosh HD › a ][⟳]│                            │ (Quick Look)│
//   │ Pinned   │ danh sách / lưới biểu tượng    │                            │             │
//   │ Recent…  │ trạng thái                     │                            │             │
//   ├──────────┴────────────────────────────────┴────────────────────────────┴─────────────┤
//   │ thanh tiến độ job (khi có)                                                           │
//   └──────────────────────────────────────────────────────────────────────────────────────┘
//
// Sở hữu một AppController (VirtualFS + TabManager + JobQueue riêng, như mỗi cửa sổ Windows). Lệnh menu đi
// qua responder chain tới đây (NSWindowController đứng sau NSWindow trong chain).
#import <AppKit/AppKit.h>

#include <optional>
#include <vector>

#include "AppController.h"
#include "DropPolicy.h"
#include "UiTypes.h"
#include "macos/MacTags.h"
#include "persist/SessionFile.h"

@class EPPaneController;

@interface EPWindowController : NSWindowController <NSWindowDelegate, NSToolbarDelegate, NSSplitViewDelegate>

// session: khôi phục bố cục (kiểu xem, cột, vị trí...) và tab của phiên; nullptr = cửa sổ mới mặc định.
// tabs: tab mở thêm (đường dẫn từ Finder / Dock / tách tab); frame: vị trí (tách tab ra cửa sổ mới).
- (instancetype)initWithSession:(const Session*)session
                           tabs:(const std::vector<SessionTab>&)tabs
                      workspace:(uint64_t)workspaceId
                          frame:(std::optional<NSRect>)frame;

+ (NSArray<EPWindowController*>*)allWindows;   // cửa sổ đang mở (kể cả đang chạy nền)
+ (EPWindowController*)frontmost;              // cửa sổ chính đang hiện trên cùng, hoặc nil

- (AppController*)app;   // nullptr sau khi cửa sổ đóng
- (TabManager*)tabs;

// --- Trạng thái hiển thị (dùng chung cho mọi tab của cửa sổ, lưu trong phiên) ---
@property(nonatomic, readonly) ViewMode viewMode;
@property(nonatomic, readonly) BOOL showHidden;
@property(nonatomic, readonly) BOOL showExtensions;
@property(nonatomic, readonly) BOOL dualPane;
- (const std::vector<int>&)columns;     // id cột đang hiện, theo thứ tự (kColName luôn đầu)
- (float)columnWidth:(int)column;
- (void)setColumnWidth:(float)width forColumn:(int)column;
- (void)setColumn:(int)column visible:(BOOL)visible;
- (void)setColumnOrder:(const std::vector<int>&)order;   // người dùng kéo đổi chỗ cột (không dựng lại bảng)

// --- Panel / tab ---
- (EPPaneController*)paneFor:(PaneSide)side;
- (PaneSide)activeSide;
- (void)activatePane:(PaneSide)side;
- (const TabState*)activeTab:(PaneSide)side;
- (void)newTab:(PaneSide)side path:(const Path&)path activate:(BOOL)activate;
// Đã có tab (ở panel đang hiện) mở đúng thư mục này → chuyển sang tab đó; ngược lại mở tab mới.
- (TabId)openTab:(const Path&)path side:(PaneSide)side activate:(BOOL)activate;
- (void)closeTab:(TabId)tabId;   // tab cuối của panel trái → đóng cửa sổ; của panel phải → tắt hai panel
- (void)navigate:(TabId)tabId to:(const Path&)path;
- (void)navigateActive:(const Path&)path;
- (void)goUp:(TabId)tabId;       // từ gốc một volume → "Computer", chọn sẵn volume vừa rời
- (void)revealPath:(const Path&)path;   // mở thư mục chứa ở tab đang hoạt động và chọn mục
- (void)expectSelection:(TabId)tabId name:(const Utf8&)name dir:(const Path&)dir;
- (void)moveTab:(TabId)tabId toSide:(PaneSide)side slot:(size_t)slot;
- (void)detachTab:(TabId)tabId toScreenPoint:(NSPoint)point;   // kéo tab ra ngoài → cửa sổ mới
- (NSString*)dragTokenForTab:(TabId)tabId;
- (BOOL)acceptTabToken:(NSString*)token side:(PaneSide)side slot:(size_t)slot;
- (NSMenu*)menuForTab:(TabId)tabId;
- (NSMenu*)tabListMenu:(PaneSide)side;

// --- Lệnh trên mục ---
- (std::vector<Path>)selectedPaths:(PaneSide)side;
- (void)openPaths:(const std::vector<Path>&)paths inNewTab:(BOOL)newTab;   // thư mục: mở; file: app mặc định
- (void)submitJob:(JobType)type sources:(std::vector<Path>)sources target:(const Path&)target;
- (void)deletePaths:(std::vector<Path>)paths permanent:(BOOL)permanent;
- (void)renamePath:(const Path&)path tab:(TabId)tabId to:(NSString*)newName;
- (BOOL)isCut:(const Path&)path;
- (NSMenu*)menuForItems:(const std::vector<Path>&)paths side:(PaneSide)side;   // chuột phải mục
- (NSMenu*)backgroundMenu:(PaneSide)side;                                    // chuột phải vùng trống
- (void)pinFolder:(const Path&)path;
- (void)unpinFolder:(const Path&)path;
- (void)leaveVolume:(const Path&)root;   // tab đang ở trong volume → "Computer" (trước khi Eject)
- (void)ejectVolume:(const Path&)root;

// --- Tag Finder (chỉ macOS) ---
- (void)applyTag:(const macos::FinderTag&)tag toPaths:(const std::vector<Path>&)paths add:(BOOL)add;
- (NSMenu*)tagsMenuFor:(const std::vector<Path>&)paths;   // menu con "Tags ▸" (đánh dấu tag đang có)

// --- Sidebar ---
@property(nonatomic) uint32_t sidebarCollapsed;   // bit (1 << SidebarSection) = mục đang thu gọn (lưu trong phiên)

// --- Kéo-thả file (danh sách, tab, sidebar dùng chung) ---
// targetDir rỗng: thả vào "Pinned" (ghim thư mục).
- (NSDragOperation)dropOperationFor:(id<NSDraggingInfo>)info targetDir:(const Path&)targetDir;
- (BOOL)performDrop:(id<NSDraggingInfo>)info targetDir:(const Path&)targetDir;
+ (NSArray<NSPasteboardType>*)fileDropTypes;

// --- Khác ---
- (void)selectionChanged:(PaneSide)side;   // preview, thanh trạng thái, toolbar
- (void)requestRender;
- (void)saveSession;
- (void)openWorkspace:(uint64_t)workspaceId newWindow:(BOOL)newWindow;
- (void)showWorkspaceMenu:(uint64_t)workspaceId at:(NSPoint)point inView:(NSView*)view;
- (void)toggleQuickLook;
- (NSWindow*)dialogOwner;
- (BOOL)hasActiveOperations;   // job đang chạy hoặc xung đột đang chờ trả lời
- (Session)currentSession;

@end
